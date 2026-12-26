/*
 * NMXAccel (kexts/NVRM/accel, PolyForm Noncommercial 1.0.0 with the rest of this directory):
 * Pure, host-testable 120 Hz pacing, per-SID wait-channel routing, swap-activity coalescing,
 * and completion-policy helpers shared between nvrm-accel.cpp and tests/nmx_pacing_test.cpp.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#include <stdint.h>

namespace NmxPacing {

// Per-SID wait-channel buckets for gSurfPend / readback waiters.
// Power-of-two size so a single-surface ready/cancel/readbackEnd wakes only
// waiters hashed to that SID instead of broadcasting to every surface waiter.
static constexpr unsigned kWaitBuckets = 32u;

static inline unsigned waitBucket(unsigned sid) {
    return sid & (kWaitBuckets - 1u);
}

static inline uint32_t bucketBit(unsigned sid) {
    return 1u << waitBucket(sid);
}

// Compute the exact 32-bit wait-channel bitmask to wake for nvSurfCancel:
//  - Single-SID cancel (id != 0): only bucketBit(id) (covers both pending and readback waiters for id).
//  - Wildcard cancel with !resource (clientClose or global reset): gSurfReadback.taint(0) affects all
//    readback waiters, so every bucket (~0u) must wake.
//  - Resource-scoped cancel (id == 0, resource != nullptr): union of canceled pending slots' buckets.
static inline uint32_t cancelWakeMask(unsigned id, bool hasResource, uint32_t canceledSlotMask) {
    if (id) return bucketBit(id);
    if (!hasResource) return ~0u;
    return canceledSlotMask;
}

// O(1) fast-path check for nvSurfMark's cancellation-capacity reservation.
// Exact invariant: when !slotOccupied && !idInvalid, we require
//   (canceledCap - canceledCount) > needed && orphanAvailable > needed
// Since needed <= pendCap (at most one active entry per gSurfPend slot), whenever
// canceledCount == 0 and orphanAvailable > pendCap (and canceledCap > pendCap),
// the reservation is guaranteed satisfied without scanning gCanceledFrames[256].
static inline bool reserveFastOk(bool slotOccupied, bool idInvalid,
                                 unsigned canceledCount, unsigned canceledCap,
                                 unsigned orphanAvailable, unsigned pendCap) {
    if (slotOccupied || idInvalid) return true;
    return canceledCount == 0u && canceledCap > pendCap && orphanAvailable > pendCap;
}

static inline bool reserveExactOk(bool slotOccupied, bool idInvalid,
                                  unsigned canceledCount, unsigned canceledCap,
                                  unsigned orphanAvailable, unsigned needed) {
    if (slotOccupied || idInvalid) return true;
    const unsigned available = canceledCount <= canceledCap ? (canceledCap - canceledCount) : 0u;
    return available > needed && orphanAvailable > needed;
}

// Coalesce duplicate intelxeDispSwapActivity calls within one frame window on MTL UMA.
// WindowServer commits (selector=0 pending mark) and the present worker (nmxEarlySwap)
// fire ~87 us apart for the same frame; disp_swap_hold_ms is 120 ms (min knob 10 ms).
// Coalescing within 4 ms eliminates 2-3x redundant IntelXe gDispCall / gDevLock wakeups
// per 120 Hz frame while still waking immediately after any idle gap >= 4 ms.
static constexpr uint64_t kSwapCoalesceNs = 4000000ull;

struct SwapCoalescer {
    uint64_t lastNs;

    bool shouldNotify(uint64_t nowNs, uint64_t windowNs = kSwapCoalesceNs) const {
        const uint64_t prev = __atomic_load_n(&lastNs, __ATOMIC_ACQUIRE);
        if (!prev || nowNs < prev) return true;
        return (nowNs - prev) >= windowNs;
    }

    void recordNotified(uint64_t nowNs) {
        __atomic_store_n(&lastNs, nowNs, __ATOMIC_RELEASE);
    }

    void reset() {
        __atomic_store_n(&lastNs, 0ull, __ATOMIC_RELEASE);
    }
};

// Suppress false GPU disp_boost requests when a primary UMA frame's deadline had already
// passed before nmxPresent even entered (NmxTrace::Entry, not Producer). Miss counters
// remain unaffected so telemetry stays 100% honest; BMG (hasDeadline == false) always boosts.
static inline bool shouldBoostOnDue(bool hasDeadline, uint64_t enterNs, uint64_t deadlineNs) {
    if (hasDeadline && deadlineNs && enterNs > deadlineNs) return false;
    return true;
}

// Only a measured primary scanout with a matching producer can train MTL's
// miss controller. A first/sparse frame or one submitted with almost no
// budget is poor evidence that a faster GT would have helped. The raw
// deadline/producer trace is independent of this policy.
struct ProducerWindow {
    uint64_t period, gap, enter, due, marked, settled; // ns

    bool interactive() const {
        return period && gap && gap <= 2 * period + period / 2 && enter && due > enter;
    }
    bool matched() const {
        return interactive() && marked && marked <= enter && enter - marked <= 2 * period &&
               settled >= enter && due - marked >= period / 3;
    }
    bool gpuMiss() const { return matched() && settled >= due; }
    bool pressured() const {
        return matched() && (settled >= due || due - settled <= period / 10) &&
               settled - marked >= period / 2;
    }
};

// Default for debug.nmxaccel_finish_direct (presentcost): enabled on MTL UMA so steady-state
// flips complete directly on IntelXeFB's VBL thread without a thread_call worker hop; kept 0
// on BMG dGPU for bit-for-bit zero regression. Overridable via nmxfindirect / sysctl.
static inline int defaultFinishDirect(bool uma) {
    return uma ? 1 : 0;
}

// Bounded flip wait in nmxIopAsyncStart (microseconds): fall back to 8000 us when the
// framebuffer has not published a mode-specific NVRMFlipWaitUs (>= 50000 us default).
static inline uint64_t flipWaitUsBound(uint64_t rawUs) {
    if (!rawUs || rawUs >= 50000ull) return 8000ull;
    return rawUs;
}

// Late-settled VBlank miss recovery for nvSurfWaitReadyDue:
// If the producer cleared gSurfPend (i == 32) right around/after the VBlank deadline `dueTicks`
// before the waiter re-entered its loop check, the waiter would otherwise break out without
// firing onDue (silently dropping ~10% of real producer VBlank misses from IntelXe disp_boost
// and misclassifying them as Unknown in NmxTrace::classify).
// Fire onDue once outside gSurfPendLock iff MTL UMA, dueTicks != 0 (not already fired in-loop),
// and the matched producer settle timestamp genuinely crossed dueTicks.
// Always false on BMG (!uma) or when settledTicks is unmatched (0) for bit-for-bit zero regression.
static inline bool shouldNotifyLateSettled(bool uma, uint64_t dueTicks, uint64_t settledTicks) {
    return uma && dueTicks != 0ull && settledTicks >= dueTicks;
}

// Format-gated IORegistry property probes for the 120 Hz hot path:
// BGRA frames (100% of SDR desktop / scroll_burst traffic) never need IntelXeFBPacked10 or
// IntelXeFBHdrReady, so gating fb->copyProperty() on the FourCC avoids 4 IORegistry lock
// acquisitions per frame (480/s, 3 synchronously on WindowServer's performTransaction thread)
// while preserving exact l10r/RGhA/HDR/BMG semantics.
static inline bool needsPacked10Prop(uint32_t fmt, bool packed10Enabled) {
    return packed10Enabled && fmt == 0x6c313072u; // 'l10r'
}

static inline bool needsHdrProp(uint32_t fmt) {
    return fmt == 0x52476841u; // 'RGhA'
}

} // namespace NmxPacing
