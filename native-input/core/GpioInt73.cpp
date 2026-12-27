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
        map.bit>=32 || !map.io.read || !map.io.write || !map.io.waitMicrosecond ||
        ((map.padCfg0|map.status|map.enable)&3) || map.status==map.enable ||
        map.padCfg0==map.status || map.padCfg0==map.enable) return false;
    enable(false);
    configured=busy=false;
    // Intel PADCFG_DW0 model: GPIO input, inverted level, aggregate GPI0 interrupt (no direct IOxAPIC route).
    constexpr unsigned fields=(15u<<10)|(3u<<8)|(15u<<17)|(1u<<23)|(3u<<25);
    constexpr unsigned input=(1u<<8)|(1u<<23);
    saved=read(map.padCfg0);
    write(map.padCfg0,(saved&~fields)|input);
    if ((read(map.padCfg0)&fields)!=input) {
        write(map.padCfg0,saved);
        return false;
    }
    write(map.status,mask()); // W1C, never echo a shared status word
    configured=true;
    return true;
}

void GpioInt73::arm() {
    if (!configured) return;
    busy=false;
    enable(true);
}

bool GpioInt73::pending(unsigned irq) {
    return configured && !busy && irq==map.irq && (read(map.enable)&mask()) &&
           (read(map.status)&mask());
}

bool GpioInt73::claim(unsigned irq) {
    if (!pending(irq)) return false;
    busy=true;
    enable(false);
    // W1C status may outlive the pulse. Sample the actual line as well.
    auto asserted=[&]{return map.asserted ? map.asserted(map.io.context) :
                                     bool(read(map.padCfg0)&2);};
    const bool low=asserted();
    map.io.waitMicrosecond(map.io.context);
    if (!low || !asserted() || !(read(map.status)&mask())) {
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
    write(map.padCfg0,saved);
    configured=busy=false;
}
}
