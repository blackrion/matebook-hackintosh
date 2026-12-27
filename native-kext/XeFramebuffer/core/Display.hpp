// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace xe {
struct PanelMode {
    // EDO142, startup-timing on FLMH-XX-PCB. Keep the measured clock,
    // including the small difference from the nominal 120 Hz.
    static constexpr unsigned width = 2880, hSyncStart = 3036, hSyncEnd = 3068, hTotal = 3250;
    static constexpr unsigned height = 1920, vSyncStart = 1944, vSyncEnd = 1950, vTotal = 2048;
    static constexpr uint64_t clockHz = 798718757;
    static constexpr uint64_t frameNs = (1000000000ULL * hTotal * vTotal + clockHz/2) / clockHz;
    unsigned w = width, h = height, hz = 120, bpc = 10, pitch = width * 4;
    bool rgb10a2 = true, tile4 = true;
    bool valid() const;
};

// Serialized display events. Each accepted target stays queued until the
// producer signals and the frame is latched. No implicit replacement.
class DisplayPipe {
    struct Flip { uint64_t id, target; bool ready; };
    Flip ring[4]{};
    unsigned head = 0, count = 0;
    uint64_t lastVbl = 0, lastID = 0, lastTarget = 0;
    bool delayed=false;
    uint64_t misses = 0, late = 0;
public:
    bool enqueueFlip(const PanelMode &, uint64_t id, uint64_t target);
    bool produced(uint64_t id);
    uint64_t vblank(uint64_t sequence);
    uint64_t vbl_miss() const { return misses; }
    uint64_t late_prod() const { return late; }
    bool latchedLate() const { return delayed; }
    unsigned pending() const { return count; }
};
}
