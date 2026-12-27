// SPDX-License-Identifier: MIT
#include "GpioInt73.hpp"

namespace flmh {
void GpioInt73::enable(bool on) {
    unsigned v=read(map.enable);
    write(map.enable,on ? v|mask() : v&~mask());
    read(map.enable);
}

bool GpioInt73::prepare() {
    if (map.pin!=73 || map.irq!=8 || !map.hostOwned || !map.unlocked ||
        !map.asserted || map.bit>=32 || !map.io.read || !map.io.write || !map.io.waitMicrosecond ||
        ((map.padCfg0|map.status|map.enable)&3) || map.status==map.enable ||
        map.padCfg0==map.status || map.padCfg0==map.enable) return false;
    enable(false);
    configured=busy=false;
    // Intel PADCFG_DW0 model: GPIO input, inverted level, IOxAPIC route.
    constexpr unsigned fields=(15u<<10)|(3u<<8)|(15u<<17)|(1u<<23)|(3u<<25);
    constexpr unsigned input=(1u<<8)|(1u<<20)|(1u<<23);
    write(map.padCfg0,(read(map.padCfg0)&~fields)|input);
    if ((read(map.padCfg0)&fields)!=input) return false;
    write(map.status,mask()); // W1C, never echo a shared status word
    configured=true;
    return true;
}

void GpioInt73::arm() {
    if (!configured) return;
    busy=false;
    enable(true);
}

bool GpioInt73::claim(unsigned irq) {
    if (!configured || busy || irq!=8 || !(read(map.enable)&mask()) ||
        !(read(map.status)&mask())) return false;
    busy=true;
    enable(false);
    // W1C status may outlive the pulse. Sample the actual line as well.
    const bool low=map.asserted(map.io.context);
    map.io.waitMicrosecond(map.io.context);
    if (!low || !map.asserted(map.io.context) || !(read(map.status)&mask())) {
        write(map.status,mask());
        arm();
        return false;
    }
    write(map.status,mask());
    return true;
}

void GpioInt73::quiet() {
    if (!configured) return;
    enable(false);
    write(map.status,mask());
    configured=busy=false;
}
}
