// SPDX-License-Identifier: MIT
#include "Interrupt.hpp"
namespace xe {
// 7D55 IntelXe/IntelXe.cpp:4514,4604-4663. Consume both GuCs and
// RCS0, BCS0 and CCS0 user interrupts. Leave unrelated identities for their owner.
bool interrupt(XeMMIO io, Graphics &gpu, AddressSpace &space, Events events) {
    constexpr uint32_t tile = 0x190008, master = 0x190010, enable = 1u<<31;
    io.write(tile, 0);
    auto t = io.read(tile);
    if (t & ~1u) return false;
    if (!(t&1)) { io.write(tile, enable); return false; }
    io.write(tile, 1);
    auto m = io.read(master);
    if (m == ~0u) return false;
    bool ct = false, media = false, engine = false, render = false;
    bool stalled=m & ~0x10003u;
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
            if (id == ~0u || !(id & enable)) { stalled=true; continue; }
            unsigned instance=(id>>20)&63;
            unsigned cls = (id>>16)&7;
            if (cls==4 && instance==16 && (id&0xffff)==0x8000 && events.media) media=true;
            else if (instance) continue;
            else if (cls == 4 && (id&0xffff)==0x8000) ct = true;
            else if ((cls==0 || cls==3 || cls==5) && (id&0xffff)==1) {
                engine=true;
                render|=cls==0;
            }
            else continue;
            io.write(0x190060+off, id);
            ack |= 1u<<bit;
        }
        if (ack) io.write(0x190018+off, ack);
        if (ack!=dw) stalled=true;
    }
    if (ct && gpu.guc.state()==GuCTransport::enabling) gpu.guc.receive();
    if (engine && events.clients) events.clients(events.receiver);
    if (media && !events.media(events.ctx)) stalled=true;
    // A scheduling acknowledgement is not retirement. Read the GPU-written
    // stamp only on an engine event and wake after the exact token retires.
    if (render && events.stamp && events.wake) {
        auto token = events.stamp(events.ctx);
        if (space.complete(gpu, token)) {
            if (events.retired) events.retired(events.receiver, token);
            events.wake(events.ctx, token);
        }
    }
    if (m&0x10000) {
        if (events.display) events.display(events.receiver,m);
        // A callback may return early (offline framebuffer), or an
        // unsupported leaf may keep the display master asserted.
        auto ctl=io.read(0x44200);
        if (!events.display || (ctl&~0x80230000u) ||
            ((ctl&0x10000) && io.read(0x44408)) ||
            ((ctl&0x20000) && io.read(0x44418)) ||
            ((ctl&0x200000) && io.read(0x44478))) stalled=true;
    }
    // Never re-arm an unacknowledged level source in a tight MSI loop.
    if (!stalled) io.write(tile, enable);
    return !stalled && (ct || media || engine || ((m&0x10000) && events.display));
}
}
