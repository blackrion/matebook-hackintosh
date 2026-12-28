// SPDX-License-Identifier: MIT
#pragma once
#include "LpssI2C.hpp"

namespace flmh {
// Offsets relative to one validated Community mapping, supplied by the owner.
// ACPI pin and IRQ do not determine PADCFG offset or GPI group numbering.
struct Community73 {
    Registers io;
    unsigned pin, irq, padCfg0, status, enable, bit;
    bool hostOwned, unlocked;
    // Optional simulation hook. Hardware dispatch uses enabled status only.
    bool (*asserted)(void *);
    unsigned hostsw=0;
};

class GpioInt73 {
    Community73 map;
    unsigned saved=0, readback=0;
    bool prepared=false;
    bool savedEnable=false, savedHost=false;
    bool configured=false, busy=false;
    unsigned mask() const { return 1u<<map.bit; }
    unsigned read(unsigned r) { return map.io.read(map.io.context,r); }
    void write(unsigned r,unsigned v) { map.io.write(map.io.context,r,v); }
    void enable(bool on);
public:
    explicit GpioInt73(Community73 regs) : map(regs) {}
    unsigned padReadback() const { return readback; }
    bool wasPrepared() const { return prepared; }
    bool prepare();
    bool arm();
    bool pending(unsigned irq);
    bool claim(unsigned irq);
    void quiet();
};
}
