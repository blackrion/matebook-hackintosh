#pragma once
#include <dispatch/dispatch.h>
#include <notify.h>
#include <os/log.h>
#include <stdio.h>
#include <stdbool.h>

// One capture per process. Demand-paged BSS is never freed or reused while
// submitters may still hold a reference. No file or Vulkan handles are logged.
static NVSubmitRing st_once;
static const uint64_t st_frozen = UINT64_C(1) << 63;
static uint64_t st_elapsed(uint64_t a, uint64_t b) {
    return a && b > a ? b - a : 0;
}
static uint64_t st_wait_ns(const NVSubmitRecord *r) {
    return st_elapsed(r->wait_start_ns, r->wait_return_ns);
}
static uint64_t st_seq(const NVSubmitRecord *r) {
    return (r->stamp & ~st_frozen) >> 3;
}
static bool st_readable(const NVSubmitRecord *r) {
    uint64_t stamp = __atomic_load_n(&r->stamp, __ATOMIC_ACQUIRE);
    return stamp != UINT64_MAX && (stamp & st_frozen);
}
static const NVSubmitRecord *st_previous(const NVSubmitRecord *r) {
    uint64_t seq = st_seq(r);
    if (seq < 2) return NULL;
    const NVSubmitRecord *prev = &st_once.records[(seq - 2) % ST_CAP];
    return st_readable(prev) && st_seq(prev) == seq - 1 ? prev : NULL;
}
static void st_log_record(const NVSubmitRecord *r) {
    const NVSubmitProfile *p = &r->p;
    char line[640];
    snprintf(line, sizeof line,
        "seq=%llu phase=%llu cb=%llu part=%u/%u who=%.63s flags=%x rp=%u draws=%u dispatch=%u copies=%u blits=%u %ux%u fmt=%u iosurface_id=%u producer_seq=%llu mark_ns=%llu begin_ns=%llu submit_ns=%llu wait_ns=%llu settled_ns=%llu result=%d",
        st_seq(r), r->stamp & 7, p->cb, p->part, p->parts, r->who, p->flags,
        p->render_pass, p->draw, p->dispatch, p->copy, p->blit, p->width, p->height,
        p->format, p->iosurface_id, p->producer_seq, p->mark_ns, r->submit_begin_ns,
        st_elapsed(r->submit_begin_ns, r->vk_submit_end_ns), st_wait_ns(r), r->settled_ns, r->result);
    os_log(OS_LOG_DEFAULT, "NVMTLSubmit %{public}s", line);
}
static void st_close_capture(void) {
    __atomic_store_n(&st_active, NULL, __ATOMIC_RELEASE);
    unsigned count = 0, busy = 0, producers = 0;
    const NVSubmitRecord *slow = NULL, *producer = NULL, *behind = NULL;
    uint64_t worst_age = 0, worst_prev = 0;
    // Freeze published slots. A racing phase writer wins the CAS (skip it)
    // or sees a different stamp and cannot touch the payload.
    for (unsigned i = 0; i < ST_CAP; ++i) {
        NVSubmitRecord *r = &st_once.records[i];
        uint64_t stamp = __atomic_load_n(&r->stamp, __ATOMIC_ACQUIRE);
        if (!stamp) continue;
        if (stamp == UINT64_MAX || !__atomic_compare_exchange_n(&r->stamp, &stamp,
                stamp | st_frozen, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) { ++busy; continue; }
        ++count;
        if (!slow || st_wait_ns(r) > st_wait_ns(slow)) slow = r;
    }
    for (unsigned i = 0; i < ST_CAP; ++i) {
        const NVSubmitRecord *r = &st_once.records[i];
        if (!st_readable(r) || !r->p.producer_seq) continue;
        ++producers;
        uint64_t age = st_elapsed(r->p.mark_ns, r->settled_ns ?: r->wait_return_ns);
        if (!producer || age > worst_age) { producer = r; worst_age = age; }
        const NVSubmitRecord *prev = st_previous(r);
        if (prev && (!behind || st_wait_ns(prev) > worst_prev)) {
            behind = r; worst_prev = st_wait_ns(prev);
        }
    }
    os_log(OS_LOG_DEFAULT, "NVMTLSubmit closed records=%u busy=%u producers=%u dropped=%llu overwritten=%llu max_age_ns=%llu max_prev_wait_ns=%llu",
        count, busy, producers, __atomic_load_n(&st_once.dropped, __ATOMIC_RELAXED),
        __atomic_load_n(&st_once.overwritten, __ATOMIC_RELAXED), worst_age, worst_prev);
    const NVSubmitRecord *pairs[] = { behind, producer, slow };
    const NVSubmitRecord *sent[6];
    unsigned n = 0;
    for (unsigned i = 0; i < 3; ++i) if (pairs[i]) {
        const NVSubmitRecord *pair[] = { st_previous(pairs[i]), pairs[i] };
        for (unsigned j = 0; j < 2; ++j) {
            if (!pair[j]) continue;
            unsigned k = 0;
            while (k < n && sent[k] != pair[j]) ++k;
            if (k == n) { sent[n++] = pair[j]; st_log_record(pair[j]); }
        }
    }
}
static void st_register_trigger(void) {
    const char *name = getprogname();
    if (!name || (strcmp(name, "WindowServer") && strcmp(name, "nvmtl-submit-probe"))) return;
    char key[96];
    snprintf(key, sizeof key, "com.intelxe.nvmtl.submit_trace.%d", getpid());
    dispatch_queue_t q = dispatch_queue_create("com.intelxe.nvmtl.submit_trace", DISPATCH_QUEUE_SERIAL);
    int token;
    uint32_t status = notify_register_dispatch(key, &token, q, ^(int t) {
        static bool fired;
        if (fired) return;
        fired = true;
        notify_cancel(t);
        __atomic_store_n(&st_active, &st_once, __ATOMIC_RELEASE);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), q, ^{ st_close_capture(); });
        os_log(OS_LOG_DEFAULT, "NVMTLSubmit opened pid=%d", getpid());
    });
    if (status) os_log_error(OS_LOG_DEFAULT, "NVMTLSubmit registration failed status=%u", status);
}
