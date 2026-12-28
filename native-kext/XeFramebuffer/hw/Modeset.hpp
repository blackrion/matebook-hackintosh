// SPDX-License-Identifier: MIT
#pragma once
#include "GOP.hpp"

namespace xe {
// Sleepable display gate held. Fixed SST, unchanged link, pinned GOP or producer-owned Tile4.
// Wait on the hardware frame counter, never on callbacks that need the gate.
struct Modeset {
    enum Result { Applied, Unchanged, Unsafe, Timeout, Late, Readback, Lost };
    GOP boot{};
    unsigned bootColor=0;
    static constexpr unsigned tile4=5u<<10, layout=7u<<10, color=0x701cc;
    static bool tiled(const GOP &g, unsigned pinned) {
        return pinned && g.surface==pinned && g.strideBlocks()==PanelMode::width*4/128 &&
            (g.ctl&(layout|(1u<<9)))==tile4 &&
            uint64_t(pinned)+uint64_t(g.strideBlocks())*128*PanelMode::height<=(1ull<<32);
    }
    static constexpr unsigned frame=0x70040, line=0x70000, vt=0x6000c,
        blank=0x60010, sync=0x60014, ctl=0x70180, stride=0x70188, surf=0x7019c;
    static constexpr unsigned formatMask=(31u<<23)|(1u<<20);
    static constexpr unsigned pulse=((PanelMode::vSyncEnd-1)<<16)|(PanelMode::vSyncStart-1);
    Scanout startup() const { return {1,unsigned(boot.native())}; }
    bool matches(const XeMMIO &io, Scanout mode, unsigned pinned=0, bool linear=false) const {
        GOP g{};
        return GOP::probe(DisplayRead::from(io),g) && g.native(mode) && g.link()==boot.link() &&
            (linear ? (pinned && !mode.depth && boot.link()==8 && g.surface==pinned && g.linear(mode.id)) :
             pinned ? ((mode.depth || boot.link()==8) && tiled(g,pinned) && io.read(color)==(1u<<13)) :
             (g.surface==boot.surface && g.strideBlocks()==boot.strideBlocks())) &&
            !((g.ctl^boot.ctl)&~(formatMask|(pinned?layout:0))) && io.read(blank)==g.v && io.read(sync)==pulse;
    }
    static bool safe(const XeMMIO &io) {
        // VRR, PSR, PSR2, FBC, underrun, DC5/6 and asynchronous flips.
        return !((io.read(0x60420)|io.read(0x60800)|io.read(0x60900)|
                  io.read(0x43208)|io.read(0x44408))>>31) &&
               !(io.read(0x60940)>>28) && !(io.read(0x45504)&3) && !(io.read(ctl)&(1u<<9));
    }
    static bool boundary(const XeMMIO &io, unsigned before, void (*pause)()) {
        for (unsigned i=0;i<40;++i) {
            pause();
            auto now=io.read(frame);
            if (now!=before && now!=~0u && (io.read(line)&0xfffff)<960) return true;
        }
        return false;
    }
    Result program(const XeMMIO &io, Scanout mode, void (*pause)(), unsigned pinned, bool restoreColor) const {
        auto epoch=io.read(frame);
        if (epoch==~0u || !safe(io) || (io.read(line)&0xfffff)>=960) return Late;
        unsigned total=((mode.total()-1)<<16)|(PanelMode::height-1);
        io.write(blank,total);
        io.write(sync,pulse);
        io.write(vt,total);
        if (restoreColor) io.write(color,bootColor);
        io.write(stride,pinned ? PanelMode::width*4/128 : boot.strideBlocks());
        io.write(ctl,(boot.ctl&~formatMask)|mode.plane()|(pinned?tile4:0));
        io.write(surf,pinned ? pinned : boot.surface); // arm plane last
        (void)io.read(surf); // posting read, SURFLIVE may still refer to the old frame
        if (io.read(frame)!=epoch || !boundary(io,epoch,pause)) return Late;
        return matches(io,mode,pinned) && (!restoreColor || io.read(color)==bootColor) && safe(io) ? Applied : Readback;
    }
    bool handBack(const XeMMIO &io,unsigned displayed,unsigned armed,void (*pause)()) const {
        auto known=[&](unsigned value) {
            return value!=~0u && (value==boot.surface || (displayed && value==displayed) ||
                                  (armed && value==armed));
        };
        if (!boot.linear() || !safe(io) || !known(io.read(surf)) || !known(io.read(0x701ac)))
            return false;
        if (!armed && matches(io,startup())) return true;
        if (!boundary(io,io.read(frame),pause) || !known(io.read(surf)) || !known(io.read(0x701ac)))
            return false;
        return program(io,startup(),pause,0,true)==Applied;
    }
    Result change(const XeMMIO &io, Scanout from, Scanout to, void (*pause)(), unsigned pinned=0) const {
        if (!to.valid() || !boot.linear() || !matches(io,from,pinned)) return Unsafe;
        if (from.id==to.id && from.depth==to.depth) return Unchanged;
        if (!safe(io)) return Unsafe;
        if (!boundary(io,io.read(frame),pause)) return Timeout;
        if (!matches(io,from,pinned) || !safe(io)) return Unsafe;
        // Never reinterpret a producer's packed 10-bit pixels as BGRA.
        // A depth change hands scanout back to the separate linear GOP.
        auto result=program(io,to,pause,to.depth?pinned:0,pinned && !to.depth);
        if (result==Applied) return Applied;
        if (!boundary(io,io.read(frame),pause) || program(io,startup(),pause,0,pinned!=0)!=Applied)
            return Lost;
        return result;
    }
};
}
