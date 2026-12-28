// SPDX-License-Identifier: MIT
#include "VBlank.hpp"
namespace xe {
Panel::Result VBlank::handle(DisplayEdges edges, Transaction &pipe, uint64_t ns, bool expired) {
    if (edges.secondary) ++pipeB;
    if (edges.hotplug) ++hotplug;
    if (edges.primary) {
        uint32_t delta = reset ? 1 : edges.frame-last;
        if (delta && delta < 0x80000000 && ns && sequence <= UINT64_MAX-delta) {
            reset = false;
            last = edges.frame;
            sequence += delta;
            return pipe.vblank(sequence, ns, expired);
        }
    }
    return Panel::Result::Idle;
}
}
