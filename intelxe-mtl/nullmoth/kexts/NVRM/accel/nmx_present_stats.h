/*
 * NMXAccel (kexts/NVRM/accel, PolyForm Noncommercial 1.0.0 with the rest of this directory): where the time of one
 * presented frame goes, stage by stage, for debug.nmxaccel_present_us. Plain data and a formatter, so the text can be
 * checked off the machine (tests/nmx_present_stats_test.cpp).
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * A frame WindowServer presents (performTransaction -> nmxIopAsyncStart) is taken by the present worker (a thread call),
 * waits for its GPU work (the plugin's mark), has the GPU's L2 written back (intelxeL2Flush, BMG Wa_16023588340), is armed
 * as a flip that latches at the next start of vblank, is seen on the panel by IntelXeFB's VBL thread (nmxFlipDone), and
 * is finished on the worker again (signalTransactionInterrupt; on the VBL thread itself with debug.nmxaccel_finish_direct,
 * nmx_finish_route.h), which is when WindowServer may present the next one.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifndef KERNEL
#include <stdio.h>   // snprintf (the kext has the kernel's)
#endif

enum NmxStage {
    kNmxStGap = 0,   // between two presents (1 / the present rate)
    kNmxStTake,      // present (or the landing of the frame it queued behind) -> the worker starts on it
    kNmxStMark,      // the wait for its GPU work
    kNmxStL2,        // the L2 write-back before the flip
    kNmxStFlip,      // armed -> IntelXeFB saw it on the panel
    kNmxStFinish,    // seen -> finished on the worker (the transaction completes)
    kNmxStTotal,     // present -> finished
    kNmxStCount
};

// Each completed transaction contributes one row. A skipped stage has no sample.
struct NmxFrame {
    uint32_t mark, flip, total;
    bool marked, flipped;
};
struct NmxWindow {
    enum { capacity = 256 };
    NmxFrame rows[capacity];
    unsigned n, next;
    void add(const NmxFrame &f) {
        rows[next] = f;
        next = (next + 1) % capacity;
        if (n < capacity) ++n;
    }
    // Source maxima span the reset interval, including failed transactions.
    uint64_t presentMax, otherMax, pendingTimeouts;
    bool legacyFormat;
    void wait(bool present, uint64_t us, bool timeout) {
        uint64_t &peak = present ? presentMax : otherMax;
        if (us > peak) peak = us;
        if (timeout) ++pendingTimeouts;
    }
    void reset() { n = next = 0; presentMax = otherMax = pendingTimeouts = 0; }
};

// Destructive nearest-rank calculation on a private snapshot. Compact and sort
// one column at a time, preserving the other columns and their validity bits.
static inline int nmxWindowFormat(char *b, size_t len, NmxWindow &w)
{
    if (!len) return 0;
    size_t at = 0;
    for (unsigned col = 0; col < 3; ++col) {
        uint32_t NmxFrame::*field = col == 0 ? &NmxFrame::mark : col == 1 ? &NmxFrame::flip : &NmxFrame::total;
        unsigned n = 0, slow = 0, twice = 0;
        for (unsigned i = 0; i < w.n; ++i) {
            if ((!col && !w.rows[i].marked) || (col == 1 && !w.rows[i].flipped)) continue;
            uint32_t v = w.rows[i].*field;
            slow += v > 8333;
            twice += v > 16667;
            unsigned j = n++;
            while (j && w.rows[j-1].*field > v) {
                w.rows[j].*field = w.rows[j-1].*field;
                --j;
            }
            w.rows[j].*field = v;
        }
        auto rank = [&](unsigned p) { return n ? w.rows[(n*p - 1)/100].*field : 0u; };
        int r = snprintf(b + at, len - at, "%s%s n %u p50 %u p95 %u p99 %u max %u over_8333us %u over_16667us %u",
                         col ? " | " : "", !col ? "mark" : col == 1 ? "flip" : "total",
                         n, rank(50), rank(95), rank(99), rank(100), slow, twice);
        if (r < 0) { b[at] = 0; break; }
        if ((size_t)r >= len - at) return (int)len - 1;
        at += (size_t)r;
    }
    if (!w.legacyFormat && at < len) {
        int r = snprintf(b + at, len - at, " | wait_src present_max_us=%llu other_max_us=%llu pending_timeouts=%llu",
            (unsigned long long)w.presentMax, (unsigned long long)w.otherMax, (unsigned long long)w.pendingTimeouts);
        if (r > 0) at += (size_t)r < len - at ? (size_t)r : len - at - 1;
    }
    return (int)at;
}

struct NmxStat { uint64_t n, sum, max; };

static inline void nmxStatAdd(NmxStat &s, uint64_t us)
{
    s.n++; s.sum += us;
    if (us > s.max) s.max = us;
}

static inline const char *nmxStageName(int i)
{
    static const char *const k[kNmxStCount] = { "gap", "take", "mark", "l2", "flip", "finish", "total" };
    return i >= 0 && i < kNmxStCount ? k[i] : "?";
}

// "name n avg max" per stage, in microseconds; the length written (at most n - 1)
static inline int nmxStatsFormat(char *b, size_t n, const NmxStat *st)
{
    if (!n) return 0;
    b[0] = 0;
    size_t at = 0;
    for (int i = 0; i < kNmxStCount; i++) {
        const NmxStat &s = st[i];
        const int r = snprintf(b + at, n - at, "%s%s n %llu avg %llu max %llu", i ? " | " : "", nmxStageName(i),
                         (unsigned long long)s.n, (unsigned long long)(s.n ? s.sum / s.n : 0), (unsigned long long)s.max);
        if (r > 0) at += (size_t)r;
        if (at >= n) { at = n - 1; break; }
    }
    return (int)at;
}
