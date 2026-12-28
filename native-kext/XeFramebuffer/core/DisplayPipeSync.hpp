// SPDX-License-Identifier: MIT
#pragma once
#include "Display.hpp"

namespace xe {
// Single pending flip. Serialized IRQ and producer timeline in monotonic ns.
// Guard is supplied by the caller, not an assumed hardware latency.
class DisplayPipeSync {
public:
    struct Stats {
        uint64_t skipped = 0, latched = 0, missed = 0, lateFence = 0;
        int64_t phaseErrorNs = 0;
    };
    bool arm(uint64_t fence, uint64_t guardNs);
    bool signal(uint64_t fence, uint64_t ns);
    uint64_t vblank(uint64_t sequence, uint64_t ns, bool hardwareReady = true);
    void setPeriod(uint64_t ns) { period=ns; }
    void cancel() { target = readyAt = 0; }
    const Stats &stats() const { return counters; }
private:
    Stats counters{};
    uint64_t period=PanelMode::frameNs;
    uint64_t seq = 0, stamp = 0, target = 0, guard = 0;
    uint64_t lastTarget = 0, watermark = 0, signaledAt = 0, readyAt = 0;
    bool missed = false;
};
}
