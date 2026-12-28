// SPDX-License-Identifier: MIT
#pragma once
#include "DisplayEdges.hpp"
#include "../core/Transaction.hpp"
namespace xe {
class VBlank {
    uint64_t sequence = 0;
    uint32_t last = 0;
    uint32_t pipeB=0, hotplug=0;
    bool reset = true;
public:
    // Display power loss may reset FRMCOUNT. Keep the software timeline.
    void rebase() { reset=true; }
    uint32_t externalCount() const { return pipeB; }
    uint32_t connections() const { return hotplug; }
    uint64_t count() const { return sequence; }
    Panel::Result handle(DisplayEdges, Transaction &, uint64_t ns, bool expired = false);
    Panel::Result handle(XeMMIO io, Transaction &pipe, uint32_t master, uint64_t ns, bool expired = false) {
        DisplayEdges edges;
        edges.capture(io, master);
        return handle(edges, pipe, ns, expired);
    }
};
}
