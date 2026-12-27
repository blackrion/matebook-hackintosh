// SPDX-License-Identifier: MIT
#include "DisplayPipeSync.hpp"

namespace xe {
bool DisplayPipeSync::arm(uint64_t fence, uint64_t guardNs) {
    if (!seq || target || !fence || fence <= lastTarget || guardNs >= Panel::frameNs) return false;
    lastTarget = target = fence;
    // Already signaled when armed. Use the latest observed signal conservatively.
    if (watermark >= fence) readyAt = signaledAt;
    guard = guardNs;
    missed = false;
    return true;
}

bool DisplayPipeSync::signal(uint64_t fence, uint64_t ns) {
    if (fence <= watermark || !ns || ns < signaledAt || ns < stamp) return false;
    watermark = fence;
    signaledAt = ns;
    if (target && watermark >= target && !readyAt) readyAt = ns;
    return true;
}

uint64_t DisplayPipeSync::vblank(uint64_t sequence, uint64_t ns) {
    if (sequence <= seq || ns <= stamp || ns < signaledAt) return 0;
    uint64_t gap = sequence - seq;
    if (seq) {
        if (gap > INT64_MAX / Panel::frameNs || ns - stamp > INT64_MAX) return 0;
        counters.phaseErrorNs = int64_t(ns - stamp) - int64_t(gap * Panel::frameNs);
        counters.skipped += gap - 1;
    }
    seq = sequence;
    stamp = ns;
    if (!target) return 0;
    bool ready = readyAt && ns - readyAt >= guard;
    if (!missed && (gap > 1 || !ready)) {
        missed = true;
        ++counters.missed;
        if (!ready) ++counters.lateFence;
    }
    if (!ready) return 0;
    ++counters.latched;
    uint64_t id = target;
    target = readyAt = 0;
    return id;
}
}
