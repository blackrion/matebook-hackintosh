// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Modes.hpp"
#include "../../XeGraphics/hw/Hardware.hpp"
namespace xe {
// Pipe A, primary plane. See Panel.cpp and IntelXeFB/IntelXeFB.cpp.
// A synchronous borrowed view, deliberately without write or delay callbacks.
class DisplayRead {
    void *ctx;
    uint32_t (*load)(void *, uint32_t);
    explicit DisplayRead(const XeMMIO &io) : ctx(io.ctx), load(io.load) {}
public:
    uint32_t read(uint32_t r) const {
        return load && !(r & 3) && r >= 0x40000 && r < 0x180000 ? load(ctx,r) : ~0u;
    }
    static DisplayRead from(const XeMMIO &io) {
        return DisplayRead(io);
    }
};
struct GOP {
    uint32_t conf, ddi, ctl, surface, stride, live, size, pos, offset, h, v, misc;
    static GOP sample(DisplayRead r) {
        return {r.read(0x70008),r.read(0x60400),r.read(0x70180),r.read(0x7019c),
                r.read(0x70188),r.read(0x701ac),r.read(0x70190),r.read(0x7018c),
                r.read(0x701a4),r.read(0x60000),r.read(0x6000c),r.read(0x70030)};
    }
    static bool probe(DisplayRead r, GOP &out) {
        auto a = sample(r), b = sample(r);
        if (__builtin_memcmp(&a,&b,sizeof(a)) || a.conf == ~0u ||
            (a.conf & 0xc0000000) != 0xc0000000 || a.ddi == ~0u || !(a.ddi >> 31) ||
            a.ctl == ~0u || !(a.ctl >> 31) || (a.surface & 4095) || a.surface != a.live ||
            !a.stride || a.stride > 4095 || a.size == ~0u || a.h == ~0u || a.v == ~0u)
            return false;
        out = a;
        return true;
    }
    bool native(Scanout mode={1,1}) const {
        using M = PanelMode;
        return h == ((M::hTotal-1)<<16 | (M::width-1)) &&
               mode.matches(v,ctl) &&
               size == ((M::height-1)<<16 | (M::width-1)) && !pos && !offset &&
               (ddi & 0xff70000e) == 0x8a100006 && (misc & 0xfc) == 0x20;
    }
    // Both layouts use four bytes per pixel on the same 10-bit SST link.
    bool startup() const { return native() || native({1,0}); }
    bool present(volatile uint64_t *gsm) const {
        const auto end=uint64_t(surface)+uint64_t(stride)*64*PanelMode::height;
        if (!gsm || !stride || end>(1ull<<32)) return false;
        for (uint64_t addr=surface;addr<end;addr+=4096) {
            auto entry=gsm[addr/4096];
            if (!(entry&1) || entry==UINT64_MAX) return false;
        }
        return true;
    }
    // Only flat linear GGTT can be exposed through the CPU aperture.
    bool linear(uint64_t length, unsigned id=1) const {
        constexpr unsigned bytes = PanelMode::width * 4 * PanelMode::height;
        return (native({id,0}) || native({id,1})) && !(ctl & ((7u<<10)|(1u<<9))) &&
               stride == PanelMode::width*4/64 && uint64_t(surface)+bytes <= length;
    }
};
}
