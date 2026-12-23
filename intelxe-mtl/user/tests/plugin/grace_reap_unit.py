#!/usr/bin/env python3
"""Compile the production grace drain with host-only handles and destroy callbacks."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[3] / 'nullmoth/plugin/nvmtl_vk.c').read_text()
start = source.index('\n}', source.index('static uint64_t nvmtl_grace_bound(void)\n{')) + 2
end = source.index('static int nvmtl_grace_defer(', start)
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define nvlog(...) ((void)0)
#define clock_gettime_nsec_np(clock) 3000000000ull
#define COUNT 20003
typedef struct { unsigned id; } handle;
typedef struct { handle b, i; uint64_t seq, seq0, t; int image; } nvmtl_grace_ent;
static nvmtl_grace_ent *g_gr;
static uint32_t g_gr_n;
static uint64_t g_gr_total, g_gr_reaped, g_sub_seq = 10;
static _Atomic uint64_t g_sub_wm;
static pthread_mutex_t g_gr_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread int t_grace_reaping;
static void nvmtl_grace_reap(void);
static unsigned char seen[COUNT];
static unsigned calls, depth, peak, reenter;
static uintptr_t lo, hi;
static __attribute__((noinline)) void destroy(handle *h, unsigned image) {
    volatile char marker;
    uintptr_t sp = (uintptr_t)&marker;
    if (sp < lo) lo = sp;
    if (sp > hi) hi = sp;
    assert(t_grace_reaping && h->id < COUNT && (h->id & 1) == image);
    assert(!seen[h->id]++);
    assert(!pthread_mutex_trylock(&g_gr_lock));
    pthread_mutex_unlock(&g_gr_lock);
    calls++;
    if (++depth > peak) peak = depth;
    if (reenter && depth == 1) {
        g_sub_wm = 10;
        nvmtl_grace_reap();
        assert(t_grace_reaping);
    }
    depth--;
}
static void nvmtl_vk_image_destroy_now(handle *h) { destroy(h, 1); }
static void nvmtl_vk_buffer_destroy_body(handle *h) { destroy(h, 0); }
'''
tests = r'''
static void run(unsigned n, int nested) {
    g_gr = calloc(n, sizeof(*g_gr)); assert(g_gr);
    g_gr_total = g_gr_n = n; g_gr_reaped = calls = peak = 0;
    lo = UINTPTR_MAX; hi = 0; reenter = nested; g_sub_wm = 9;
    for (unsigned i = 0; i < n; i++) {
        seen[i] = 0;
        g_gr[i] = (nvmtl_grace_ent){ {i}, {i}, nested && i ? 10 : 9, 10, 3000000000ull, i & 1 };
    }
    nvmtl_grace_reap();
    printf("n=%u nested=%d stack_span=%zu peak=%u destroyed=%u held=%u\n", n, nested, (size_t)(hi-lo), peak, calls, g_gr_n);
    fflush(stdout);
    assert(!g_gr_n && calls == n && g_gr_reaped == n && !t_grace_reaping);
    assert(peak == 1 && hi-lo < 1024);
    free(g_gr);
}
static void check_watermarks(void) {
    nvmtl_grace_ent entries[] = {
        { {0}, {0}, 12, 9, 1000000000ull, 0 }, // exactly 2 s: still held
        { {1}, {1}, 12, 9, 999999999ull, 1 },  // old and seq0 complete
        { {2}, {2}, 12, 10, 999999999ull, 0 }, // seq0 outstanding
    };
    g_gr = entries; g_gr_n = g_gr_total = 3; g_sub_wm = 9;
    g_gr_reaped = calls = reenter = 0;
    seen[0] = seen[1] = seen[2] = 0;
    t_grace_reaping = 1;
    nvmtl_grace_reap();
    assert(t_grace_reaping && calls == 1 && seen[1] && g_gr_n == 2);
    assert(g_gr[0].b.id == 0 && g_gr[1].b.id == 2);
    g_sub_wm = 10;
    nvmtl_grace_reap();
    assert(calls == 2 && seen[2] && g_gr_n == 1);
    g_sub_wm = 12;
    nvmtl_grace_reap();
    assert(calls == 3 && seen[0] && !g_gr_n && g_gr_reaped == 3);
}
int main(void) {
    run(32, 0); run(2048, 0); run(COUNT, 0); run(COUNT, 1);
    check_watermarks();
    return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'grace'
    subprocess.run(['clang', '-std=c11', '-O1', '-fno-optimize-sibling-calls',
                    '-pthread', '-x', 'c', '-', '-o', exe], check=True,
                   input=fixture + source[start:end] + tests, text=True)
    subprocess.run([exe], check=True)
