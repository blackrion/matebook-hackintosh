// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "nmx_dynamic_depth.hpp"
#include "nmx_vbldue.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

using namespace NmxPacing;
static constexpr uint64_t period = 8333333, start = 1000000000;

static void attribution() {
    const ProducerWindow hit{period, period, start + 200000, start + period, start, start + period};
    assert(hit.interactive() && hit.gpuMiss() && hit.pressured());
    auto p = hit;
    p.settled = p.due - period / 10;
    assert(p.pressured() && !p.gpuMiss());       // still working in the last tenth
    --p.settled;
    assert(!p.pressured());
    for (auto gap : {uint64_t(0), 3 * period, 8 * period, uint64_t(120000000)}) {
        p = hit; p.gap = gap;                  // initial, sparse, lock-screen cadence, idle exit
        assert(!p.gpuMiss() && !p.pressured());
    }
    p = hit; p.due = 0; assert(!p.gpuMiss());   // no measured phase
    p = hit; p.enter = p.due; assert(!p.gpuMiss());
    p = hit; p.enter = p.due + 1; assert(!p.gpuMiss());
    p = hit; p.marked = 0; assert(!p.gpuMiss()); // overwritten or unmatched producer
    p = hit; p.settled = 0; assert(!p.gpuMiss());
    p = hit; p.marked = p.enter + 1; assert(!p.gpuMiss());
    p = hit; p.marked -= 3 * period; assert(!p.gpuMiss());
    p = hit; p.due = p.enter + 100000; assert(!p.gpuMiss()); // CPU ate the budget
    p = hit; p.settled = p.due - 1; assert(!p.gpuMiss());  // late worker, on-time producer
}

static void admission() {
    for (int mode : {0, 1, 2, kAdaptiveDepth}) {
        for (bool uma : {false, true}) for (unsigned head : {0u, 1u}) {
            assert(!canQueue(mode, uma, head, true, true));
            assert(canQueue(mode, uma, head, false, false) == (mode == 2));
            assert(canQueue(mode, uma, head, true, false) ==
                   (mode == 2 || (mode == kAdaptiveDepth && uma && !head)));
        }
    }
    DynamicDepth d{};
    Admission slot{};
    const ProducerWindow heavy{period, period, start + 200000, start + period, start, start + 9000000};
    assert(!d.arm(11, heavy, true)); // no confirmed front
    d.live(11, true);
    assert(!d.arm(11, heavy, true) && !d.arm(12, heavy, false)); // same SID or ineligible flip
    assert(d.arm(12, heavy, true));
    slot.publish(d.front, 12);
    assert(slot.protects(11) && slot.grant() == 12);
    assert(!slot.accepts(0) && !slot.accepts(11) && !slot.accepts(12) && slot.accepts(13));
    assert(slot.consume() && !slot.consume() && !slot.accepts(14));
    assert(slot.protects(11)); // claiming/revoking a slot cannot retire the scanned surface
    d.reuse(); // a two-buffer producer asks to overwrite the scanned front
    assert(!d.deep && d.twoSurfaces);
    slot.retire(); d.live(12, false);
    assert(!slot.protects(11) && !d.arm(11, heavy, true));
    d.live(11, false);
    assert(!d.arm(12, heavy, true)); // no repeated wait on A/B rotation
    d.live(12, false);
    assert(d.arm(13, heavy, true) && !d.twoSurfaces); // actual third surface
    d.live(13, false);
    auto recovering = heavy;
    recovering.settled = start + 6800000;
    assert(!recovering.pressured());
    assert(d.arm(11, recovering, true)); // retain overlap while a heavy burst winds down
    d.live(11, true);
    d.live(12, false);                    // non-consecutive recovery resets the streak
    for (unsigned i = 0; i < kRecoveryFrames; ++i) {
        assert(d.deep);
        d.live(11 + i, true);
    }
    assert(!d.deep && d.promotions == 2 && d.demotions == 2);
    assert(!d.arm(11, recovering, true)); // no cold promotion from a merely expensive on-time frame
    assert(d.arm(11, heavy, true));
    auto idle = heavy; idle.gap = 100000000;
    assert(!d.arm(12, idle, true) && !d.deep);
    d.reset(); assert(!d.front && !d.arm(12, heavy, true));
}

struct Result {
    uint64_t missed, maxLatency, grants, lastLive;
};

// Event simulation. The next render can begin after early admission, but
// neither its worker nor its latch can overtake the preceding SURFLIVE.
static Result simulate(int mode, bool spike, bool uma = true) {
    DynamicDepth d{};
    Result r{};
    uint64_t live = start, release = start, priorEnter = 0;
    for (unsigned i = 0; i < 120; ++i) {
        const uint64_t mark = release + 300000;
        const uint64_t enter = mark + 200000 > live ? mark + 200000 : live + 10000;
        const uint64_t cost = spike && i == 40 ? 11000000 :
                              spike && i == 41 ? 9500000 :
                              spike && i == 42 ? 8600000 : 1800000;
        const uint64_t settled = mark + cost;
        const uint64_t arm = (settled > enter ? settled : enter) + 50000;
        const uint64_t due = nmxVblDueNs(enter, live, period);
        const uint64_t nextLive = nmxVblDueNs(arm, live, period);
        assert(nextLive > live);
        r.missed += (nextLive - live) / period - 1;
        if (nextLive - mark > r.maxLatency) r.maxLatency = nextLive - mark;
        const unsigned sid = 11 + i % 3;
        ProducerWindow p{period, priorEnter ? enter - priorEnter : 0, enter, due,
                         settled >= enter ? mark : 0, settled >= enter ? settled : 0};
        const bool granted = adaptive(mode, uma, 0) && d.arm(sid, p, true);
        const bool overlap = canQueue(mode, uma, 0, granted, false);
        if (overlap) ++r.grants;
        release = overlap ? arm : nextLive;
        d.live(sid, nextLive == due);
        live = nextLive;
        priorEnter = enter;
        if (i > 45) assert(!d.deep && !granted);
    }
    r.lastLive = live;
    return r;
}

int main() {
    attribution();
    admission();
    const auto cheap = simulate(kAdaptiveDepth, false), serial = simulate(0, false), fixed = simulate(2, false);
    assert(!cheap.missed && !cheap.grants && cheap.maxLatency == serial.maxLatency);
    assert(fixed.maxLatency > cheap.maxLatency && fixed.grants == 120);
    const auto burst = simulate(kAdaptiveDepth, true), baseline = simulate(0, true), bmg = simulate(kAdaptiveDepth, true, false);
    assert(baseline.missed == 3 && burst.missed == 1 && burst.grants == 3);
    assert(baseline.lastLive - burst.lastLive == 2 * period);
    assert(!bmg.grants && bmg.missed == baseline.missed && bmg.lastLive == baseline.lastLive);
    std::printf("nmx_dynamic_depth_test: cheap extra latency %llu ns, fixed depth 2 extra %llu ns, "
                "burst missed refreshes %llu -> %llu, grants %llu, BMG grants %llu\n",
                (unsigned long long)(cheap.maxLatency - serial.maxLatency), (unsigned long long)(fixed.maxLatency - serial.maxLatency),
                (unsigned long long)baseline.missed, (unsigned long long)burst.missed,
                (unsigned long long)burst.grants, (unsigned long long)bmg.grants);
}
