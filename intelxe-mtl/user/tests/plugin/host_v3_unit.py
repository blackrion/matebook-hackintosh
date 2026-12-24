#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the production HOST acquisition, submit handoff and retry paths with fake IOKit/GCD."""
from pathlib import Path
import subprocess
import tempfile

plugin = Path(__file__).resolve().parents[3] / 'nullmoth/plugin'
source = (plugin / 'nvmtl_vk.c').read_text()
host = (plugin / 'nvmtl_host_v3.inc').read_text()
quarantine = (plugin / 'nvmtl_quarantine.h').read_text()


def section(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


fixture = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <dispatch/dispatch.h>
#include <IOKit/IOKitLib.h>
#include "nvmtl_isync_list.h"
#include "../../kernel/IntelXe/uapi/drm.h"
#include "../../kernel/IntelXe/uapi/intelxe_surface_v3.h"
typedef struct { nvmtl_isync_list isync; int dead, shared_sync, sync_failed, cb; } nvk_cmdbuf;
static int g_state = 1;
static long nvmtl_gpu_wait_budget_ms(void) { return 100; }
static void (*queued)(void *);
static void *context;
static void enqueue(void *p, void (*fn)(void *)) { assert(!queued); context = p; queued = fn; }
static void tick(void) { assert(queued); void (*fn)(void *) = queued; queued = NULL; fn(context); }
#define dispatch_after_f(when, queue, arg, fn) enqueue(arg, fn)
static unsigned serial, live[3], closed, aborts, imports;
static _Atomic unsigned ready, blocked, attempts;
static int mock_ioctl(struct drm_intelxe_surface_v3 *q) {
    assert(q->sid && q->sid <= 2);
    unsigned *p = &live[q->sid];
    switch (q->op) {
    case XE_V3_ACQUIRE_READ: case XE_V3_ACQUIRE_WRITE:
        if (*p || blocked == q->sid) return EBUSY;
        *p = ++serial; q->lease = *p; return 0;
    case XE_V3_ABORT:
        assert(q->lease && *p == q->lease); ++aborts; break;
    case XE_V3_PUBLISH:
        assert(q->lease && *p == q->lease); ++attempts;
        if (!(ready & (1u << q->sid))) return EAGAIN;
        break;
    case XE_V3_RELEASE: assert(!*p); return 0;
    default: abort();
    }
    *p = 0; q->lease = 0; return 0;
}
#define IOConnectCallScalarMethod(port, op, in, ni, out, no) (*(out) = mock_ioctl((void *)(uintptr_t)(in)[1]), KERN_SUCCESS)
#define IOServiceClose(port) (++closed)
'''
fixture += section(quarantine, 'typedef struct nvmtl_lease_hold', '// Never retain')
fixture += section(host, 'typedef struct NVHostView', '// Returns 0 for legacy')
fixture += r'''
enum { NVMTL_HOST_DEFER = 1, NVMTL_IN_FLIGHT = 2 };
typedef struct { nvk_cmdbuf *c; nvmtl_lease_hold *host; int phase; } nvmtl_inflight;
static void nvmtl_cmd_retire(nvk_cmdbuf *c) { c->cb = 0; }
'''
fixture += section(source, 'static int nvmtl_submit_reserved(', 'static int nvmtl_submit_reserved(nvk_cmdbuf *c, nvmtl_inflight *f, const char *who)\n{')
fixture += r'''
static int attach_error, import_error;
static int nvmtl_submit_reserved(nvk_cmdbuf *c, nvmtl_inflight *f, const char *who) {
    assert(c->cb && c->shared_sync && !c->sync_failed);
    for (unsigned i = 0; i < c->isync.n; ++i) assert(live[nvmtl_isync_sids(&c->isync)[i]]);
    ++imports;
    if (import_error) return -1;
    f->phase = NVMTL_IN_FLIGHT;
    if (attach_error) return -2;
    nvhost_submitted(f->host);
    return 0;
}
static int finish(nvmtl_inflight *f) {
'''
fixture += section(source, '    const int host_error = nvhost_complete(f->host', '    // Preserve the exact fence')
fixture += r'''
    return host_error;
}
static NVHostView *view(unsigned sid) {
    NVHostView *v = calloc(1, sizeof *v); assert(v);
    v->port = v->q.handle = v->q.sid = sid;
    v->next = nvhost_views; nvhost_views = v; ++nvhost_count; return v;
}
static nvk_cmdbuf command(int write) {
    nvk_cmdbuf c = {.cb = 1}; assert(!nvmtl_isync_add(&c.isync, 1, write)); return c;
}
static void *complete_peer(void *unused) {
    while (atomic_load(&attempts) < 2) sched_yield();
    ready = 2; return NULL;
}
int main(void) {
    NVHostView *a = view(1), *b = view(2);
    nvmtl_inflight f, next;
    nvk_cmdbuf c = command(1); assert(!nvmtl_isync_add(&c.isync, 2, 0));
    blocked = 2;
    assert(nvmtl_vk_submit_ahead_at(&c, &f, "busy") == NVMTL_HOST_DEFER);
    assert(!imports && !live[1] && !live[2] && aborts == 1 && c.cb && !c.sync_failed);
    blocked = 0; import_error = 1;
    assert(nvmtl_vk_submit_begin_at(&c, &f, "partial import") == -1);
    assert(!live[1] && !live[2] && aborts == 3);
    import_error = 0; attach_error = 1; ready = 4;
    assert(nvmtl_vk_submit_begin_at(&c, &f, "attach") == -2);
    assert(a->owner && !b->owner && !f.host && queued && live[1] && !live[2]);
    memset(&c, 0xa5, sizeof c); memset(&f, 0xa5, sizeof f);
    g_state = -1; tick(); assert(queued && live[1]);
    ready = 2; tick(); assert(!queued && !live[1] && !a->owner);
    attach_error = 0; g_state = 1;
    for (int write = 0; write <= 1; ++write) {
        c = command(write); ready = 0; attempts = 0;
        assert(!nvmtl_vk_submit_ahead_at(&c, &f, "first"));
        nvk_cmdbuf later = command(0);
        assert(nvmtl_vk_submit_ahead_at(&later, &next, "defer") == NVMTL_HOST_DEFER);
        assert(!later.sync_failed && later.cb && !next.host && live[1]);
        pthread_t peer; assert(!pthread_create(&peer, NULL, complete_peer, NULL));
        assert(!nvmtl_vk_submit_begin_at(&later, &next, "worker"));
        pthread_join(peer, NULL);
        assert(!finish(&f) && a->owner == next.host && live[1]);
        assert(!finish(&next) && !live[1] && !queued);
    }
    c = command(1); ready = 0;
    assert(!nvmtl_vk_submit_begin_at(&c, &f, "wait error / recovery"));
    nvhost_release(a); assert(a->retired && !closed);
    assert(finish(&f) == EAGAIN && queued && !f.host && a->owner);
    tick(); assert(queued && !closed);
    ready = 2; tick(); assert(!queued && !live[1] && closed == 1);
    nvhost_release(b); assert(!nvhost_count && !nvhost_views && closed == 2);
    puts("host_v3_unit PASS H2 H3 M1 (mock IOKit, submit, GCD)");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'host_v3'
    subprocess.run(['clang', '-O1', '-g', '-std=gnu11', '-pthread', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-fno-omit-frame-pointer', '-I', plugin,
                    '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
    subprocess.run([exe], timeout=15, check=True)
