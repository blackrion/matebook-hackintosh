// SPDX-License-Identifier: MIT
#pragma once
#include "../abi/25G342/Diagnostics.hpp"
#include "../core/TouchpadPower.hpp"

namespace flmh {
// See Mapping.md for the registry snapshot and upstream register derivation.
struct MeteorLake {
    static constexpr unsigned community=0xe0d10000, size=0x10000;
    static constexpr unsigned bit=1u<<9, status=0x208, enable=0x218;
    static bool controller(Registers io,uint64_t physical,uint64_t length) {
        if (!physical || (physical&4095) || length!=4096) return false;
        unsigned caps=io.read(io.context,0x2fc), type=io.read(io.context,0xfc);
        FLMH_LOG("FLMHTouchpad: I2C0 0x2fc=%08x 0xfc=%08x\n",caps,type);
        return !(caps&0xf0) && type==0x44570140;
    }
    static bool resolve(Registers io,uint64_t physical,uint64_t length,Community73 &out) {
        if (physical!=community || length!=size) return false;
        auto get=[&](unsigned reg){return io.read(io.context,reg);};
        unsigned rev=get(0)>>16, base=get(12);
        unsigned owner=get(0xc4),host=get(0x148),lock=get(0x120),tx=get(0x124),irq=get(enable);
        FLMH_LOG("FLMHTouchpad: GPIO rev=%x base=%x 0xc4=%x 0x148=%x 0x120=%x 0x124=%x 0x218=%x\n",
                 rev,base,owner,host,lock,tx,irq);
        if (rev<0x94 || rev==0xffff || base<0x220 || (base&15) ||
            base>size-39*16 || (owner&0xf0) || !(host&bit) ||
            ((lock|tx|irq)&bit)) return false;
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
