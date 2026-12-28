// SPDX-License-Identifier: MIT
#pragma once
#include "GOP.hpp"

namespace xe {
// Sleepable display gate held. Fixed SST, unchanged link, pinned linear aperture.
// Wait on the hardware frame counter, never on callbacks that need the gate.
struct Modeset {
    enum Result { Applied, Unchanged, Unsafe, Timeout, Late, Readback, Lost };
    GOP boot{};
    static constexpr unsigned frame=0x70040, line=0x70000, vt=0x6000c,
        blank=0x60010, sync=0x60014, ctl=0x70180, stride=0x70188, surf=0x7019c;
    static constexpr unsigned formatMask=(31u<<23)|(1u<<20);
    static constexpr unsigned pulse=((PanelMode::vSyncEnd-1)<<16)|(PanelMode::vSyncStart-1);
    Scanout startup() const { return {1,unsigned(boot.native())}; }
    bool matches(const XeMMIO &io, Scanout mode) const {
        GOP g{};
        return GOP::probe(DisplayRead::from(io),g) && g.native(mode) &&
            g.surface==boot.surface && g.stride==boot.stride &&
            !((g.ctl^boot.ctl)&~formatMask) && io.read(blank)==g.v && io.read(sync)==pulse;
    }
    static bool safe(const XeMMIO &io) {
        // VRR, PSR, PSR2, FBC, underrun, DC5/6 and asynchronous flips.
        return !((io.read(0x60420)|io.read(0x60800)|io.read(0x60900)|
                  io.read(0x43208)|io.read(0x44408))>>31) &&
               !(io.read(0x45504)&3) && !(io.read(ctl)&(1u<<9));
    }
    static bool boundary(const XeMMIO &io, unsigned before, void (*pause)()) {
        for (unsigned i=0;i<40;++i) {
            pause();
            auto now=io.read(frame);
            if (now!=before && now!=~0u && (io.read(line)&0xfffff)<960) return true;
        }
        return false;
    }
    Result program(const XeMMIO &io, Scanout mode, void (*pause)()) const {
        auto epoch=io.read(frame);
        if (epoch==~0u || !safe(io) || (io.read(line)&0xfffff)>=960) return Late;
        unsigned total=((mode.total()-1)<<16)|(PanelMode::height-1);
        io.write(blank,total);
        io.write(sync,pulse);
        io.write(vt,total);
        io.write(stride,boot.stride);
        io.write(ctl,(boot.ctl&~formatMask)|mode.plane());
        io.write(surf,boot.surface); // arm plane last
        if (io.read(surf)!=boot.surface) return Readback;
        if (io.read(frame)!=epoch || !boundary(io,epoch,pause)) return Late;
        return matches(io,mode) && safe(io) ? Applied : Readback;
    }
    Result change(const XeMMIO &io, Scanout from, Scanout to, void (*pause)()) const {
        if (!to.valid() || !boot.linear(1ull<<32) || !matches(io,from)) return Unsafe;
        if (from.id==to.id && from.depth==to.depth) return Unchanged;
        if (!safe(io)) return Unsafe;
        if (!boundary(io,io.read(frame),pause)) return Timeout;
        if (!matches(io,from) || !safe(io)) return Unsafe;
        auto result=program(io,to,pause);
        if (result==Applied) return Applied;
        if (!boundary(io,io.read(frame),pause) || program(io,startup(),pause)!=Applied)
            return Lost;
        return result;
    }
};
}
