// SPDX-License-Identifier: MIT
#include "VBlank.hpp"
namespace xe {
// IntelXeFB/IntelXeFB.cpp:135-140,5073-5124, FRMCOUNT(0).
Panel::Result VBlank::handle(XeMMIO io, Transaction &pipe, uint32_t master, uint64_t ns, bool expired) {
    using R = Panel::Result;
    constexpr uint32_t ctl = 0x44200, iir = 0x44408, pipeA = 1u<<16;
    if (master == ~0u || !(master & pipeA)) return R::Idle;
    auto status = io.read(ctl);
    if (status == ~0u || !(status & (pipeA|(1u<<17)|(1u<<21)))) return R::Idle;
    io.write(ctl, 0);
    // Two edges may be latched before the work loop runs. Consume the
    // second VBlank, never unrelated bits. FRMCOUNT accounts for both.
    auto acknowledge=[&](uint32_t reg) {
        io.write(reg,1);
        auto queued=io.read(reg);
        if (queued!=~0u && (queued&1)) io.write(reg,1);
    };
    if (status&(1u<<17)) {
        auto b=io.read(0x44418);
        if (b!=~0u && (b&1)) { acknowledge(0x44418); ++pipeB; }
    }
    if (status&(1u<<21)) {
        auto h=io.read(0x44478);
        if (h && h!=~0u) { io.write(0x44478,h); ++hotplug; }
    }
    auto bits = (status&pipeA)?io.read(iir):0;
    auto result = R::Idle;
    if (bits != ~0u && (bits&1)) {
        acknowledge(iir);
        auto frame = io.read(0x70040);
        uint32_t delta = reset ? 1 : frame-last;
        if (delta && delta < 0x80000000 && ns && sequence <= UINT64_MAX-delta) {
            reset = false;
            last = frame;
            sequence += delta;
            result = pipe.vblank(sequence, ns, expired);
        }
    }
    io.write(ctl, status & (1u<<31));
    return result;
}
}
