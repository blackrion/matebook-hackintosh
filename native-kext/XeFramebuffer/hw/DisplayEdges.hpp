// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/hw/Hardware.hpp"
namespace xe {
// Only the MSI owner touches interrupt registers. Pass values, never BARs,
// across the unlocked handoff to IOFramebuffer.
struct DisplayEdges {
    uint32_t frame=0;
    bool primary=false, secondary=false, hotplug=false;
    bool any() const { return primary || secondary || hotplug; }

    bool capture(XeMMIO io, uint32_t master) {
        *this={};
        constexpr uint32_t ctl=0x44200, enable=1u<<31, a=1u<<16, b=1u<<17, hpd=1u<<21;
        if (master==~0u || !(master&a)) return false;
        auto status=io.read(ctl);
        if (status==~0u) return false;
        bool clean=!(status&~(enable|a|b|hpd));
        if (!(status&(a|b|hpd))) return clean;
        io.write(ctl,0);
        auto take=[&](uint32_t reg,uint32_t mask) {
            auto bits=io.read(reg);
            bool seen=false;
            // Display IIR can hold two edges. Preserve foreign bits and
            // quarantine a stuck source even if CTL drops while masked.
            for (unsigned n=0; n<2 && bits!=~0u && (bits&mask); ++n) {
                seen=true;
                io.write(reg,bits&mask);
                bits=io.read(reg);
            }
            if (bits) clean=false;
            return seen;
        };
        if (status&b) secondary=take(0x44418,1);
        if (status&hpd) hotplug=take(0x44478,~0u);
        if (status&a) {
            primary=take(0x44408,1);
            if (primary) frame=io.read(0x70040);
        }
        io.write(ctl,status&enable);
        auto after=io.read(ctl);
        return clean && !((after^status)&enable) && !(after&~(enable|a|b|hpd)) &&
               (any() || !(after&(a|b|hpd)));
    }
};
}
