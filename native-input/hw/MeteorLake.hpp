// SPDX-License-Identifier: MIT
#pragma once
#include "../abi/25G342/Diagnostics.hpp"
#include "../core/TouchpadPower.hpp"

namespace flmh {
// See Mapping.md for the registry snapshot and upstream register derivation.
struct MeteorLake {
    static constexpr unsigned community=0xe0d10000, size=0x10000;
    static constexpr unsigned bit=1u<<9, status=0x208, enable=0x218;
    struct Probe {
        unsigned caps=0, clock=0, before=0, after=0, type=0;
    };
    static bool controller(Registers io,uint64_t physical,uint64_t length,Probe &probe) {
        if (!physical || (physical&4095) || length!=4096) return false;
        auto get=[&](unsigned reg){return io.read(io.context,reg);};
        probe.caps=get(0x2fc);
        probe.clock=get(0x200);
        probe.before=get(0x204);
        if ((probe.caps&0xf0) || probe.before==~0u) return false;
        io.write(io.context,0x204,probe.before|3u);
        get(0x204); // flush posted write before the settling delay
        for (unsigned i=0;i<10;++i) io.waitMicrosecond(io.context);
        probe.after=get(0x204);
        if ((probe.after&3)!=3 || probe.after==~0u) return false;
        probe.type=get(0xfc);
        return probe.type==0x44570140;
    }
    static bool resolve(Registers io,uint64_t physical,uint64_t length,Community73 &out) {
        if (physical!=community || length!=size) return false;
        auto get=[&](unsigned reg){return io.read(io.context,reg);};
        unsigned rev=get(0)>>16, base=get(12);
        if (rev<0x94 || rev==0xffff || base<0x220 || (base&15) ||
            base>size-39*16 || (get(0xc4)&0xf0)) return false;
        out={io,73,8,base+38*16,status,enable,9,true,!(get(0x120)&bit),nullptr,0x148};
        return true;
    }
};

struct InputSession {
    GpioInt73 gpio;
    LpssI2C bus;
    HidOverI2C hid;
    MtAdapter events;
    TouchpadPower power;
    InputSession(Community73 pin,Registers controller,EventSink sink)
        : gpio(pin),bus(controller),hid(bus),events(sink),power(gpio,hid,events) {}
};
}
