// SPDX-License-Identifier: MIT
#pragma once
#include "Display.hpp"

namespace xe {
// Depth indices follow IOFBConfig, not the number of bits on the eDP link.
struct Scanout {
    unsigned id=0, depth=0;
    static constexpr unsigned count=2;
    static constexpr uint64_t clock=798720000;
    static constexpr char formats[]="--------RRRRRRRRGGGGGGGGBBBBBBBB\0--BBBBBBBBBBGGGGGGGGGGRRRRRRRRRR\0";
    bool valid() const { return id>=1 && id<=count && depth<=1; }
    unsigned total() const { return id*PanelMode::vTotal; }
    unsigned hz() const { return 120/id; }
    unsigned bits() const { return depth?10:8; }
    unsigned mask(unsigned channel) const {
        return depth ? (1023u<<(10*channel)) : (255u<<(8*(2-channel)));
    }
    unsigned format() const { return depth ? 0x52473130u : 0x42475241u; } // RG10 / BGRA
    unsigned plane() const { return depth ? (2u<<24)|(1u<<20) : 4u<<24; }
    bool matches(unsigned v, unsigned ctl) const {
        return valid() && v==(((total()-1)<<16)|(PanelMode::height-1)) &&
            (ctl&((31u<<23)|(1u<<20)))==plane();
    }
    template<class Timing> void timing(Timing &t) const {
        using M=PanelMode;
        t.pixelClock=t.minPixelClock=t.maxPixelClock=clock;
        t.horizontalActive=M::width;
        t.horizontalBlanking=M::hTotal-M::width;
        t.horizontalSyncOffset=M::hSyncStart-M::width;
        t.horizontalSyncPulseWidth=M::hSyncEnd-M::hSyncStart;
        t.verticalActive=M::height;
        t.verticalBlanking=total()-M::height;
        t.verticalSyncOffset=M::vSyncStart-M::height;
        t.verticalSyncPulseWidth=M::vSyncEnd-M::vSyncStart;
    }
};
}
