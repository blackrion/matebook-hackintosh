// SPDX-License-Identifier: MIT
#pragma once
#include "../core/TouchpadPower.hpp"

namespace flmh {
// See Mapping.md for the registry snapshot and upstream register derivation.
struct MeteorLake {
    static constexpr unsigned community=0xe0d10000, size=0x10000;
    static constexpr unsigned bit=1u<<9, status=0x208, enable=0x218;
    static bool controller(Registers io,uint64_t physical,uint64_t length) {
        return physical && !(physical&4095) && length==4096 &&
            !(io.read(io.context,0x2fc)&0xf0) && io.read(io.context,0xfc)==0x44570140;
    }
    static bool resolve(Registers io,uint64_t physical,uint64_t length,Community73 &out) {
        if (physical!=community || length!=size) return false;
        auto get=[&](unsigned reg){return io.read(io.context,reg);};
        unsigned rev=get(0)>>16, base=get(12);
        if (rev<0x94 || rev==0xffff || base<0x220 || (base&15) ||
            base>size-39*16 || (get(0xc4)&0xf0) || !(get(0x148)&bit) ||
            ((get(0x120)|get(0x124)|get(enable))&bit)) return false;
        out={io,73,8,base+38*16,status,enable,9,true,true,nullptr};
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
