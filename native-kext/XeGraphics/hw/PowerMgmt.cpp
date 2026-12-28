// SPDX-License-Identifier: MIT
#include "PowerMgmt.hpp"
#include "../core/Counters.hpp"
// 7D55 reference: intelxe-mtl/kernel/IntelXe/xe_core.cpp pcStart,
// slpcParams, slpcMinSet, IntelXe.cpp mediaPcStart, GuC RC setup and GT_GFX_RC6 / GT_MEDIA_MC6 residency.
// IntelXe.cpp gpuSuspend uses MMIO CLIENT_SOFT_RESET, never SLPC CT.
namespace xe {
bool PowerMgmt::fault() {
    if (held && io.forcewake(io.ctx,id,false)) held = false;
    phase = Fault;
    return false;
}
bool PowerMgmt::wake() {
    if (!held && !io.forcewake(io.ctx,id,true)) return fault();
    held = true;
    return true;
}
bool PowerMgmt::param(uint32_t key, uint32_t mhz) {
    const uint32_t msg[] = {0x3003, (6u<<8)|2, key, mhz};
    return io.ct(io.ctx,id,msg,4);
}
bool PowerMgmt::setFloor(uint32_t mhz) {
    // GT0 requires IGNORE_EFFICIENT_FREQUENCY before lowering below RPe.
    return (id || param(28, mhz < efficient)) && param(6, mhz);
}
bool PowerMgmt::start(PowerIO bus, unsigned gt, volatile uint32_t *page, uint32_t ggtt,
                      uint32_t min, uint32_t max, uint32_t boost) {
    if ((phase != Cold && phase != Suspended) || gt > 1 || !page || !ggtt ||
        (ggtt & 4095) || ggtt > 0xffffe000u || !min || min > boost || boost > max ||
        !bus.ct || !bus.mmioSend || !bus.read || !bus.sync || !bus.forcewake || !bus.delayUs || !bus.gateIdle)
        return false;
    io = bus;
    id = gt;
    low = min;
    high = boost;
    if (!wake()) return false;
    uint32_t cap, rpe;
    auto mhz = [](uint32_t raw) { return ((raw & 0x1ff) * 50 + 1) / 3; };
    if (!io.read(io.ctx, id ? 0x138020 : 0x138000, &cap) ||
        min < mhz(cap >> 16) || max > mhz(cap) || !mhz(cap >> 16)) return fault();
    if (!id) {
        if (!io.read(io.ctx, 0x13800c, &rpe)) return fault();
        efficient = mhz(rpe);
        if (efficient < mhz(cap >> 16) || efficient > mhz(cap)) return fault();
    }
    for (unsigned i=0;i<2048;i++) page[i]=0;
    page[0]=8192;
    io.sync(io.ctx,page,8192);
    const uint32_t reset[] = {0x3003,2,ggtt,0}, rc[] = {0x3004,1};
    if (!io.ct(io.ctx,id,reset,4)) return fault();
    for (unsigned i=0;i<1000;i++) {
        io.sync(io.ctx,page,64);
        if (page[1]==3) {
            // 7D55 leaves media MIN to firmware. The host sets PG before
            // GuC RC on media, after it on render. Neither writes RC_CONTROL.
            if (!param(7,max) || (!id && !setFloor(low)) || !param(26,1) ||
                (id && !io.gateIdle(io.ctx,id)) || !io.ct(io.ctx,id,rc,2) ||
                (!id && !io.gateIdle(io.ctx,id))) return fault();
            return idle();
        }
        io.delayUs(io.ctx,1000);
    }
    return fault();
}
bool PowerMgmt::idle() {
    if (!io.read(io.ctx,residency(),&sample) || !io.forcewake(io.ctx,id,false)) return fault();
    held = false;
    polls = 0;
    phase = Idle;
    return true;
}
// Owner's 1ms timer. A residency increment proves entry, not continued sleep.
bool PowerMgmt::pollIdle() {
    if (phase != Idle) return false;
    uint32_t n;
    if (!io.read(io.ctx,residency(),&n)) return fault();
    if (n != sample) {
        graphicsCounters.add(id ? Counters::mc6_transitions : Counters::rc6_transitions);
        phase = Resident;
    }
    else if (++polls == 1000) return fault();
    return true;
}
bool PowerMgmt::submit(bool interactive) {
    if ((phase != Idle && phase != Resident && phase != Active) || jobs == ~0u || !wake()) return false;
    if (interactive && !foreground && !setFloor(high)) return fault();
    foreground += interactive;
    ++jobs;
    phase = Active;
    return true;
}
bool PowerMgmt::retire(bool interactive) {
    if (phase != Active || (interactive ? !foreground : jobs == foreground)) return false;
    if (interactive && !--foreground && !setFloor(low)) return fault();
    return --jobs || idle();
}
bool PowerMgmt::suspend() {
    if ((phase != Idle && phase != Resident) || !wake()) return false;
    if (!io.mmioSend(io.ctx,id,0x5507) || !io.forcewake(io.ctx,id,false)) return fault();
    held = false;
    phase = Suspended;
    return true;
}
}
