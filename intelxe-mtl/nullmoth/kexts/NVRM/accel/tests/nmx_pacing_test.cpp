// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// nmx_pacing_test: offline host golden tests for nmx_pacing.hpp (120 Hz pacing, per-SID wait-channel
// isolation, O(1) canceled-frame accounting equivalence, swap-activity coalescing, entry-late boost
// gating, and MTL vs BMG defaultFinishDirect zero regression).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "nmx_pacing.hpp"

static int fails, checks;
#define EQ(a, b) do { checks++; const unsigned long long x_ = (unsigned long long)(a), y_ = (unsigned long long)(b); \
    if (x_ != y_) { fails++; printf("FAIL %s:%d: %s = %llu, want %llu\n", __FILE__, __LINE__, #a, x_, y_); } } while (0)

// 1. Reproduce the global-channel thundering-herd pathology and verify per-SID bucketing
// eliminates cross-surface spurious wakeups while guaranteeing zero lost wakeups.
static void testWaitChannelIsolation() {
    using namespace NmxPacing;
    for (unsigned sid = 0; sid < 256; ++sid) {
        EQ(waitBucket(sid), sid & 31u);
        EQ(bucketBit(sid), 1u << (sid & 31u));
    }

    // Cancel wake-mask contract:
    // - single SID cancel wakes only its own bucket
    EQ(cancelWakeMask(23, false, 0), bucketBit(23));
    EQ(cancelWakeMask(23, true, bucketBit(7)), bucketBit(23));
    // - wildcard cancel without resource taints all readbacks -> must wake all 32 buckets
    EQ(cancelWakeMask(0, false, bucketBit(22)), ~0u);
    EQ(cancelWakeMask(0, false, 0), ~0u);
    // - resource-scoped cancel wakes exact union of canceled pending slots
    EQ(cancelWakeMask(0, true, 0), 0u);
    EQ(cancelWakeMask(0, true, bucketBit(22) | bucketBit(23)), bucketBit(22) | bucketBit(23));

    // Multithreaded isolation test:
    // Waiter sleeps on display SID 23 (bucket 23) while producer completes 500 offscreen marks
    // on SIDs 72..75 (buckets 8..11). Under the old global gSurfPend channel, waiter suffered
    // 500 spurious wakeups. With per-SID buckets, waiter must wake 0 times before SID 23 settles.
    std::mutex mtx;
    std::condition_variable chans[kWaitBuckets];
    bool pending[256] = {};
    pending[23] = true;
    std::atomic<bool> waiterSleeping{false};
    std::atomic<unsigned> wakeupsBeforeReady{0};
    std::atomic<bool> waiterDone{false};

    std::thread waiter([&] {
        std::unique_lock<std::mutex> lk(mtx);
        while (pending[23]) {
            waiterSleeping.store(true, std::memory_order_release);
            chans[waitBucket(23)].wait(lk);
            if (pending[23]) wakeupsBeforeReady.fetch_add(1, std::memory_order_relaxed);
        }
        waiterDone.store(true, std::memory_order_release);
    });

    while (!waiterSleeping.load(std::memory_order_acquire)) std::this_thread::yield();

    for (unsigned iter = 0; iter < 500; ++iter) {
        const unsigned otherSid = 72u + (iter & 3u); // buckets 8..11 != 23
        {
            std::lock_guard<std::mutex> lk(mtx);
            pending[otherSid] = true;
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            pending[otherSid] = false;
            chans[waitBucket(otherSid)].notify_all();
        }
    }
    // Give OS scheduler a brief window; waiter must remain undisturbed.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EQ(waiterDone.load(std::memory_order_acquire), 0);
    EQ(wakeupsBeforeReady.load(std::memory_order_acquire), 0);

    // Now settle display SID 23: waiter must wake and finish immediately.
    {
        std::lock_guard<std::mutex> lk(mtx);
        pending[23] = false;
        chans[waitBucket(23)].notify_all();
    }
    waiter.join();
    EQ(waiterDone.load(std::memory_order_acquire), 1);
    EQ(wakeupsBeforeReady.load(std::memory_order_acquire), 0);
}

// 2. Exhaustively verify O(1) reserveFastOk + reserveExactOk matches the original O(256*32) scan.
static void testReserveEquivalence() {
    using namespace NmxPacing;
    constexpr unsigned kCancCap = 256u;
    constexpr unsigned kPendCap = 32u;

    const unsigned cancCases[] = {0u, 1u, 10u, 223u, 224u, 225u, 255u, 256u};
    const unsigned orphanCases[] = {0u, 1u, 15u, 31u, 32u, 33u, 64u, 256u};
    for (int occ = 0; occ < 2; ++occ) {
        for (int inv = 0; inv < 2; ++inv) {
            for (unsigned canc : cancCases) {
                for (unsigned orphan : orphanCases) {
                    for (unsigned needed = 0; needed <= kPendCap; ++needed) {
                        const unsigned avail = kCancCap - canc;
                        const bool legacyReject = !occ && !inv && (avail <= needed || orphan <= needed);
                        const bool legacyOk = !legacyReject;
                        const bool fastOk = reserveFastOk(occ != 0, inv != 0, canc, kCancCap, orphan, kPendCap);
                        const bool combinedOk = fastOk || reserveExactOk(occ != 0, inv != 0, canc, kCancCap, orphan, kPendCap < needed ? kPendCap : needed);
                        EQ(combinedOk, legacyOk);
                        if (fastOk) EQ(legacyOk, true);
                    }
                }
            }
        }
    }
    // Common steady-state case (0 canceled frames, 256 orphan slots free) must hit O(1) fast path.
    EQ(reserveFastOk(false, false, 0, 256, 256, 32), true);
    // Any canceled frame or low orphan capacity must fall back to exact check.
    EQ(reserveFastOk(false, false, 1, 256, 256, 32), false);
    EQ(reserveFastOk(false, false, 0, 256, 32, 32), false);
}

// 3. Reproduce the 120 Hz double/triple swap-activity storm (~291k renewals / 111k flips)
// and verify SwapCoalescer collapses intra-frame duplicate notifications while preserving
// immediate wakeup after idle and immediate retry after failure.
static void testSwapCoalescer() {
    using namespace NmxPacing;
    SwapCoalescer c{};

    // Initial state always notifies.
    const uint64_t t0 = 1000000000ull; // 1.0 s
    EQ(c.shouldNotify(t0), true);

    // Failed notify does NOT record -> next caller retries immediately.
    EQ(c.shouldNotify(t0 + 50000ull), true);

    // Successful selector=0 commit mark records t0.
    c.recordNotified(t0);

    // 87 us later nmxEarlySwap runs; 150 us later second CB commits; 3.999 ms later fallback runs:
    // all coalesced into zero duplicate IntelXe gDispCall / gDevLock wakeups.
    EQ(c.shouldNotify(t0 + 87000ull), false);
    EQ(c.shouldNotify(t0 + 150000ull), false);
    EQ(c.shouldNotify(t0 + kSwapCoalesceNs - 1ull), false);

    // Exactly at window boundary (4 ms) -> notifies again.
    EQ(c.shouldNotify(t0 + kSwapCoalesceNs), true);

    // Simulate 120 Hz steady stream (8.333 ms cadence) with 2 commits + 1 earlySwap + 1 fallback per frame:
    // Without coalescing: 4 calls/frame = 480 calls/s. With coalescing: 1 call/frame = 120 calls/s.
    c.reset();
    unsigned sent = 0;
    const uint64_t frameNs = 8333333ull;
    for (unsigned f = 0; f < 120; ++f) {
        const uint64_t base = t0 + f * frameNs;
        const uint64_t points[4] = {base, base + 87000ull, base + 140000ull, base + 3500000ull};
        for (uint64_t ts : points) {
            if (c.shouldNotify(ts)) {
                c.recordNotified(ts);
                ++sent;
            }
        }
    }
    EQ(sent, 120u);

    // Reset (stop/unload) forces immediate notify again.
    c.reset();
    EQ(c.shouldNotify(t0 + 1000ull), true);

    // Clock backward / wrap defensively notifies instead of suppressing forever.
    c.recordNotified(t0 + 50000000ull);
    EQ(c.shouldNotify(t0 + 10000000ull), true);

    // Multithreaded concurrent reader/writer stress (ASAN/TSAN hygiene).
    c.reset();
    std::atomic<bool> ready{false};
    std::atomic<bool> stop{false};
    std::thread w([&] {
        while (!ready.load(std::memory_order_acquire)) {}
        for (uint64_t i = 1; i <= 50000; ++i) {
            if (i % 100 == 0) c.reset();
            else c.recordNotified(i * 1000000ull);
        }
        stop.store(true, std::memory_order_release);
    });
    ready.store(true, std::memory_order_release);
    unsigned checksSeen = 0;
    do {
        (void)c.shouldNotify(25000000000ull);
        ++checksSeen;
    } while (!stop.load(std::memory_order_acquire));
    w.join();
    EQ(checksSeen > 0, true);
}

// 4. Entry-late boost gating + BMG vs MTL UMA defaults + flipWaitUsBound.
static void testPoliciesAndBmgParity() {
    using namespace NmxPacing;

    // Entry-late (enter > deadline on primary UMA): suppress false GPU boost.
    EQ(shouldBoostOnDue(true, 10000001ull, 10000000ull), false);
    // On-time entry (enter <= deadline) with producer miss: keep GPU boost active.
    EQ(shouldBoostOnDue(true, 10000000ull, 10000000ull), true);
    EQ(shouldBoostOnDue(true,  9000000ull, 10000000ull), true);
    // Unknown phase/deadline (deadline == 0) or BMG/secondary head (hasDeadline == false): always boost.
    EQ(shouldBoostOnDue(true, 10000001ull, 0ull), true);
    EQ(shouldBoostOnDue(false, 10000001ull, 10000000ull), true);

    // BMG zero regression: finish_direct defaults to 0 on BMG (!uma) and 1 on MTL UMA.
    EQ(defaultFinishDirect(false), 0);
    EQ(defaultFinishDirect(true), 1);

    // Flip wait bound normalization.
    EQ(flipWaitUsBound(0), 8000u);
    EQ(flipWaitUsBound(50000), 8000u);
    EQ(flipWaitUsBound(100000), 8000u);
    EQ(flipWaitUsBound(10416), 10416u); // 120 Hz (5/4 * 8333)
    EQ(flipWaitUsBound(6944), 6944u);   // 180 Hz
}

// 5. Late-settled VBlank miss recovery (reproducing tok=9838/10092/10278/10416/10445 silent drop
// where producer settled 37..519 us after dueTicks and cleared gSurfPend before loop due check).
static void testLateSettledMissRecovery() {
    using namespace NmxPacing;
    const uint64_t due = 511381232000ull;

    // MTL UMA: producer settled at or after dueTicks with due still armed -> must fire onDue once.
    EQ(shouldNotifyLateSettled(true, due, due), true);
    EQ(shouldNotifyLateSettled(true, due, due + 36852ull), true);  // tok=10092 (+37 us)
    EQ(shouldNotifyLateSettled(true, due, due + 518828ull), true); // tok=10416 (+519 us)

    // Producer settled before dueTicks (even by 1 tick, e.g. tok=9867 at -7.88 us) -> not producer miss.
    EQ(shouldNotifyLateSettled(true, due, due - 1ull), false);
    EQ(shouldNotifyLateSettled(true, due, due - 7880ull), false);

    // Already fired in-loop (due zeroed to 0) or non-pending frame (due == 0) -> never double-fire.
    EQ(shouldNotifyLateSettled(true, 0ull, due + 100000ull), false);
    EQ(shouldNotifyLateSettled(true, 0ull, 0ull), false);

    // Unmatched mark (collision/missing, settledTicks == 0) -> fail-closed.
    EQ(shouldNotifyLateSettled(true, due, 0ull), false);

    // BMG dGPU (!uma): unconditionally false for bit-for-bit zero regression.
    EQ(shouldNotifyLateSettled(false, due, due), false);
    EQ(shouldNotifyLateSettled(false, due, due + 500000ull), false);

    // End-to-end waiter-exit state machine check: onDue must fire at most once across both paths.
    auto simulateWaitExit = [](bool uma, uint64_t initialDue, bool inLoopExpired,
                               bool ready, uint64_t settledTicks) {
        uint64_t due = initialDue;
        unsigned fired = 0;
        if (inLoopExpired && due) {
            due = 0;
            ++fired;
        }
        const bool missedOnExit = ready && shouldNotifyLateSettled(uma, due, settledTicks);
        if (missedOnExit) ++fired;
        return fired;
    };
    EQ(simulateWaitExit(true, due, false, true, due + 369109ull), 1u); // raced past due -> recovered
    EQ(simulateWaitExit(true, due, true,  true, due + 369109ull), 1u); // already fired in-loop -> no dup
    EQ(simulateWaitExit(true, due, false, true, due - 1000ull),   0u); // on-time -> no miss
    EQ(simulateWaitExit(true, due, false, false, due + 10000ull), 0u); // canceled/invalid -> no miss
    EQ(simulateWaitExit(false, due, false, true, due + 10000ull), 0u); // BMG -> unchanged
}

// 6. Hot-path IORegistry copyProperty format gating: BGRA/RGBA/w30r never probe HDR/Packed10 props.
static void testFormatPropertyGating() {
    using namespace NmxPacing;
    constexpr uint32_t kBgra = 0x42475241u;
    constexpr uint32_t kRgba = 0x52474241u;
    constexpr uint32_t kL10r = 0x6c313072u;
    constexpr uint32_t kW30r = 0x77333072u;
    constexpr uint32_t kRgha = 0x52476841u;

    // BGRA / RGBA / w30r must skip both IORegistry property lookups (0 copyProperty per frame).
    for (uint32_t f : {kBgra, kRgba, kW30r, 0u, 0x5231306bu}) {
        EQ(needsPacked10Prop(f, true), false);
        EQ(needsPacked10Prop(f, false), false);
        EQ(needsHdrProp(f), false);
    }
    // l10r probes IntelXeFBPacked10 only when packed10 knob is enabled, never IntelXeFBHdrReady.
    EQ(needsPacked10Prop(kL10r, true), true);
    EQ(needsPacked10Prop(kL10r, false), false);
    EQ(needsHdrProp(kL10r), false);

    // RGhA probes IntelXeFBHdrReady only, never IntelXeFBPacked10.
    EQ(needsPacked10Prop(kRgha, true), false);
    EQ(needsHdrProp(kRgha), true);
}

int main() {
    testWaitChannelIsolation();
    testReserveEquivalence();
    testSwapCoalescer();
    testPoliciesAndBmgParity();
    testLateSettledMissRecovery();
    testFormatPropertyGating();
    printf("nmx_pacing_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
