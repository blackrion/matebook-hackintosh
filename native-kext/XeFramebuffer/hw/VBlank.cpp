// SPDX-License-Identifier: MIT
#include "VBlank.hpp"
namespace xe {
// IntelXeFB/IntelXeFB.cpp:135-140,5073-5124, FRMCOUNT(0).
Panel::Result VBlank::handle(XeMMIO io, Transaction &pipe, uint32_t master, uint64_t ns, bool expired) {
    using R = Panel::Result;
    constexpr uint32_t ctl = 0x44200, iir = 0x44408, pipeA = 1u<<16;
    if (master == ~0u || !(master & pipeA)) return R::Idle;
    auto status = io.read(ctl);
    if (status == ~0u || !(status & pipeA)) return R::Idle;
    io.write(ctl, 0);
    auto bits = io.read(iir);
    auto result = R::Idle;
    if (bits != ~0u && (bits&1)) {
        auto frame = io.read(0x70040);
        io.write(iir, 1);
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
