// SPDX-License-Identifier: MIT
#include "Interrupt.hpp"
namespace xe {
// 7D55 IntelXe/IntelXe.cpp:4514,4604-4663. Only consume GT0 GuC and
// RCS0 user interrupts. Leave unrelated identities for their owner.
bool interrupt(XeMMIO io, Graphics &gpu, AddressSpace &space, Events events) {
    constexpr uint32_t tile = 0x190008, master = 0x190010, enable = 1u<<31;
    io.write(tile, 0);
    auto t = io.read(tile);
    if (t == ~0u) return false;
    if (!(t&1)) { io.write(tile, enable); return false; }
    io.write(tile, 1);
    auto m = io.read(master);
    if (m == ~0u) return false;
    bool ct = false, render = false;
    io.write(master, m & 0x10003);
    for (unsigned bank = 0; bank < 2; ++bank) {
        if (!(m & (1u<<bank))) continue;
        unsigned off = bank*4;
        auto dw = io.read(0x190018+off);
        if (dw == ~0u) return false;
        uint32_t ack = 0;
        for (unsigned bit = 0; bit < 32; ++bit) {
            if (!(dw & (1u<<bit))) continue;
            io.write(0x190070+off, 1u<<bit);
            uint32_t id = 0;
            for (unsigned n = 0; n < 100; ++n) {
                id = io.read(0x190060+off);
                if (id & enable) break;
                io.delayUS(1);
            }
            if (id == ~0u || !(id & enable) || ((id>>20)&63)) continue;
            unsigned cls = (id>>16)&7;
            if (cls == 4 && (id&0x8000)) ct = true;
            else if (!cls && (id&1)) render = true;
            else continue;
            io.write(0x190060+off, id);
            ack |= 1u<<bit;
        }
        if (ack) io.write(0x190018+off, ack);
    }
    if (ct) gpu.guc.receive();
    // A scheduling acknowledgement is not retirement. Read the GPU-written
    // stamp only on an engine event and wake after the exact token retires.
    if (render && events.stamp && events.wake) {
        auto token = events.stamp(events.ctx);
        if (space.complete(gpu, token)) {
            if (events.retired) events.retired(events.receiver, token);
            events.wake(events.ctx, token);
        }
    }
    if ((m&0x10000) && events.display) events.display(events.receiver, m);
    io.write(tile, enable);
    return ct || render || ((m&0x10000) && events.display);
}
}
