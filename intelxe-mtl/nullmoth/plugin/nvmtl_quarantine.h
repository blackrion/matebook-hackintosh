// SPDX-License-Identifier: MIT
#pragma once
// Keep the fixed-size completion ring fast. Store distant completions as
// coalesced runs until a missing fence lets the contiguous prefix catch up.
typedef struct nvmtl_run { uint64_t lo, hi; struct nvmtl_run *next; } nvmtl_run;
static nvmtl_run *g_far_done;
static void nvmtl_mark_locked(uint64_t s)
{
    uint64_t wm = atomic_load(&g_sub_wm);
    if (s <= wm) return;
    if (s - wm <= NVMTL_SUBRING) g_sub_done[s % NVMTL_SUBRING] = s;
    else {
        nvmtl_run **p = &g_far_done;
        while (*p && (*p)->hi + 1 < s) p = &(*p)->next;
        if (!*p || s + 1 < (*p)->lo) {
            nvmtl_run *r = malloc(sizeof *r);
            if (!r) return; // fail closed
            *r = (nvmtl_run){s, s, *p}; *p = r;
        } else {
            nvmtl_run *r = *p;
            if (s < r->lo) r->lo = s;
            if (s > r->hi) r->hi = s;
            if (r->next && r->hi + 1 == r->next->lo) {
                nvmtl_run *next = r->next; r->hi = next->hi; r->next = next->next; free(next);
            }
        }
    }
    for (;;) {
        if (g_far_done && g_far_done->lo <= wm + 1) {
            nvmtl_run *r = g_far_done; g_far_done = r->next;
            if (wm < r->hi) wm = r->hi;
            free(r);
        } else if (g_sub_done[(wm + 1) % NVMTL_SUBRING] == wm + 1) ++wm;
        else break;
    }
    atomic_store(&g_sub_wm, wm);
}

// A HOST lease is allocated before ACQUIRE, including its retry storage. A
// stopped generation can release ordinary storage but cannot certify writes.
// Retry the kernel's exact lease check even if no later Vulkan submit runs.
#include <dispatch/dispatch.h>
typedef struct nvmtl_lease_hold {
    int publish;
    unsigned backoff;
    int (*finish)(struct nvmtl_lease_hold *);
} nvmtl_lease_hold;
static void nvmtl_lease_retry(void *ctx);
static int nvmtl_lease_retire(nvmtl_lease_hold *h)
{
    int err = h->finish(h);
    if (!err) { free(h); return 0; }
    // Keep the same token through transient failures and permanent isolation.
    // The callback neither touches the fence pool nor advances the watermark.
    unsigned shift = h->backoff;
    if (shift < 14) ++h->backoff;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)NSEC_PER_MSEC << shift),
                     dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), h, nvmtl_lease_retry);
    return err;
}
static void nvmtl_lease_retry(void *ctx) { (void)nvmtl_lease_retire(ctx); }

// Never retain a pointer to a caller's stack inflight. Error exits leave
// the original VkFence allocated and out of the reusable fence pool.
typedef struct nvmtl_hold {
    uint64_t seq;
    unsigned gen;
    VkFence fence;
    void (*release)(void *);
    void *ctx;
    struct nvmtl_hold *next;
} nvmtl_hold;
static pthread_mutex_t g_hold_lock = PTHREAD_MUTEX_INITIALIZER;
static nvmtl_hold *g_holds;
static _Atomic int g_hold_pending;
static void nvmtl_hold_push(nvmtl_hold *h)
{
    pthread_mutex_lock(&g_hold_lock);
    h->next = g_holds; g_holds = h;
    atomic_store(&g_hold_pending, 1);
    pthread_mutex_unlock(&g_hold_lock);
}
static void nvmtl_hold_until(uint64_t seq, unsigned gen, VkFence fence, void (*release)(void *), void *ctx)
{
    nvmtl_hold *h = calloc(1, sizeof *h);
    if (!h) return; // retain on OOM, never release without evidence
    *h = (nvmtl_hold){seq, gen, fence, release, ctx, NULL};
    nvmtl_hold_push(h);
}
static void nvmtl_hold_reap(void)
{
    if (!atomic_exchange(&g_hold_pending, 0)) return;
    pthread_mutex_lock(&g_hold_lock);
    nvmtl_hold *list = g_holds; g_holds = NULL;
    pthread_mutex_unlock(&g_hold_lock);
    // No Vulkan calls or callbacks under the list lock. Prove completions
    // first, so a paired allocation can retire during this same pass.
    nvmtl_hold *actions = NULL;
    while (list) {
        nvmtl_hold *h = list; list = h->next;
        if (h->release) { h->next = actions; actions = h; continue; }
        int stopped = h->gen < 16 && (atomic_load(&g_mtl_stopped) & (1u << h->gen));
        if (!stopped && h->fence && g_state == 1 && nvmtl_wait_try_enter(NULL)) {
            stopped = pvkWaitForFences(g_dev, 1, &h->fence, VK_TRUE, 0) == VK_SUCCESS;
            nvmtl_wait_leave();
        }
        if (!stopped) { nvmtl_hold_push(h); continue; }
        nvmtl_sub_done(h->seq);
        free(h);
    }
    while (actions) {
        nvmtl_hold *h = actions; actions = h->next;
        if (g_state != 1 || h->seq > atomic_load(&g_sub_wm)) { nvmtl_hold_push(h); continue; }
        h->release(h->ctx); free(h);
    }
}
