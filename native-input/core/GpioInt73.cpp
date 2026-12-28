// SPDX-License-Identifier: MIT
#include "GpioInt73.hpp"

namespace flmh {
void GpioInt73::enable(bool on) {
    unsigned v=read(map.enable);
    write(map.enable,on ? v|mask() : v&~mask());
    read(map.enable);
}

bool GpioInt73::prepare() {
    if (map.pin!=73 || map.irq!=8 || !map.hostOwned || configured ||
        map.bit>=32 || !map.io.read || !map.io.write || !map.io.waitMicrosecond ||
        ((map.padCfg0|map.status|map.enable)&3) || map.status==map.enable ||
        map.padCfg0==map.status || map.padCfg0==map.enable) return false;
    // GPIO input, inverted level, no direct IOxAPIC/SCI/SMI/NMI route.
    // Intel PADCFG0 PMODE[13:10], RX/TX disable, routes[20:17],
    // RXINV and RXEVCFG. Ignore changing RXSTATE and unrelated bits.
    constexpr unsigned fields=(15u<<10)|(3u<<8)|(15u<<17)|(1u<<23)|(3u<<25);
    constexpr unsigned input=(1u<<8)|(1u<<23);
    prepared=false;
    readback=saved=read(map.padCfg0);
    if (!map.unlocked && (saved&fields)!=input) return false;
    savedEnable=read(map.enable)&mask();
    savedHost=map.hostsw && (read(map.hostsw)&mask());
    enable(false);
    if (read(map.enable)&mask()) return false;
    if (map.hostsw && !savedHost) {
        write(map.hostsw,read(map.hostsw)|mask());
        if (!(read(map.hostsw)&mask())) {
            enable(savedEnable);
            return false;
        }
    }
    configured=true;
    if (map.unlocked) write(map.padCfg0,(saved&~fields)|input);
    readback=read(map.padCfg0);
    if ((readback&fields)!=input) {
        quiet();
        return false;
    }
    prepared=true;
    write(map.status,mask()); // discard stale status before RESET
    return true;
}

bool GpioInt73::arm() {
    if (!configured) return false;
    // Initial arm must preserve RESET completion. Only acknowledge a claim
    // after the device has had a chance to release its level.
    if (busy) write(map.status,mask());
    busy=false;
    enable(true);
    return (read(map.enable)&mask())!=0;
}

bool GpioInt73::pending(unsigned irq) {
    return configured && !busy && irq==map.irq && (read(map.enable)&mask()) &&
           (read(map.status)&mask());
}

bool GpioInt73::claim(unsigned irq) {
    if (!pending(irq)) return false;
    busy=true;
    enable(false);
    if (map.asserted) {
        bool asserted=map.asserted(map.io.context);
        map.io.waitMicrosecond(map.io.context);
        if (!asserted || !map.asserted(map.io.context)) {
            arm();
            return false;
        }
    }
    return true;
}

void GpioInt73::quiet() {
    if (!configured) return;
    enable(false);
    write(map.status,mask());
    if (map.unlocked) write(map.padCfg0,saved);
    if (map.hostsw && !savedHost) write(map.hostsw,read(map.hostsw)&~mask());
    enable(savedEnable);
    configured=busy=false;
}
}
