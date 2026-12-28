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
    // PLANE_STRIDE[11:0] is the pitch. Preserve the raw first read for diagnostics.
    static constexpr uint32_t strideMask=0xfffu;
    uint32_t strideBlocks() const { return stride & strideMask; }
    bool sameScanout(GOP other) const {
        if (stride==~0u || other.stride==~0u) return false;
        GOP a=*this;
        a.stride=strideBlocks();
        other.stride=other.strideBlocks();
        return !__builtin_memcmp(&a,&other,sizeof(a));
    }
    static GOP sample(DisplayRead r) {
        return {r.read(0x70008),r.read(0x60400),r.read(0x70180),r.read(0x7019c),
                r.read(0x70188),r.read(0x701ac),r.read(0x70190),r.read(0x7018c),
                r.read(0x701a4),r.read(0x60000),r.read(0x6000c),r.read(0x70030)};
    }
    static bool probe(DisplayRead r, GOP &out) {
        out=sample(r); // Preserve the first raw sample even on unstable or dead MMIO.
        const auto &a=out;
        auto b=sample(r);
        if (!a.sameScanout(b) || a.conf == ~0u ||
            (a.conf & 0xc0000000) != 0xc0000000 || a.ddi == ~0u || !(a.ddi >> 31) ||
            a.ctl == ~0u || !(a.ctl >> 31) || (a.surface & 4095) || a.surface != a.live ||
            !a.strideBlocks() || a.size == ~0u || a.h == ~0u || a.v == ~0u)
            return false;
        return true;
    }
    // Display 14.00 DDI A, DP SST, four lanes. Link depth and plane
    // packing are independent (an 8-bit plane can use a 10-bit link).
    static unsigned link(uint32_t ddi, uint32_t misc) {
        switch (ddi & 0xff70000e) {
            case 0x8a000006: return (misc & 0xfc)==0 ? 8 : 0;
            case 0x8a100006: return (misc & 0xfc)==0x20 ? 10 : 0;
            default: return 0;
        }
    }
    unsigned link() const { return link(ddi,misc); }
    // Display 14.00 fixed-RR TG: VMIN == VMAX == FLIPLINE == VTOTAL-1.
    static bool fixedRefresh(const XeMMIO &io) {
        auto ctl=io.read(0x60420);
        constexpr unsigned last=PanelMode::vTotal-1;
        // i915 intel_vrr_regs.h: VMIN[15:0], VMAX and FLIPLINE[19:0].
        // 0x60a70 is TRANS_PUSH, not TRANS_VRR_STATUS (0x6042c).
        auto fixed=[&](unsigned reg,unsigned mask) {
            auto raw=io.read(reg);
            return raw!=~0u && (raw&mask)==last;
        };
        return ctl!=~0u && (!(ctl>>31) || (fixed(0x60434,0xffff) && fixed(0x60424,0xfffff) &&
               fixed(0x60438,0xfffff) && io.read(0x60a70)!=~0u));
    }
    bool native(Scanout mode={1,1}) const {
        using M = PanelMode;
        return h == ((M::hTotal-1)<<16 | (M::width-1)) &&
               mode.matches(v,ctl) &&
               size == ((M::height-1)<<16 | (M::width-1)) && !pos && !offset &&
               link()>=mode.bits();
    }
    static constexpr uint64_t bytes=uint64_t(PanelMode::width)*4*PanelMode::height;
    bool linear(unsigned id=1) const {
        return (native({id,0}) || native({id,1})) && !(ctl & ((7u<<10)|(1u<<9))) &&
               strideBlocks()==PanelMode::width*4/64 && surface==live && !(surface&4095) &&
               uint64_t(surface)+bytes<=(1ull<<32);
    }
    bool startup() const { return linear(); }
};

// Xe-LPG: BAR0 mirrors the 8 MiB GSM. A GGTT PTE with DM set names
// a byte offset from GSMBASE in BAR2, not a CPU PA or a GGTT address.
struct GOPMemory {
    volatile uint64_t *gsm;
    uint64_t bar, length;
    static constexpr uint64_t mask=0x000ffffffffff000ull, start=8ull<<20;
    uint64_t first(const GOP &g) const {
        return gsm && !(uintptr_t(gsm)&7) ? gsm[g.surface>>12] : 0;
    }
    // detect_lmembar_integrated, Wa_14019821291. Exclude WOPCM and
    // the GSC PSMI reservation from the top of stolen memory.
    uint64_t limit(const XeMMIO &io) const {
        auto read64=[&](unsigned r) {
            return (uint64_t(io.read(r+4))<<32)|io.read(r);
        };
        auto ggc=io.read(0x108040);
        auto reserved=read64(0x1082c0), psmi=read64(0x38880c);
        if (!bar || length>UINT64_MAX-bar || length<start || (ggc&0xc0)!=0xc0 ||
            ggc==~0u || reserved==UINT64_MAX || psmi==UINT64_MAX) return 0;
        unsigned gms=(ggc>>8)&255, code=(reserved>>7)&7;
        unsigned mb=gms<=4 ? gms*32 : gms>=0xf0 && gms<=0xfe ? (gms-0xef)*4 : 0;
        unsigned wopcm=code<=3 ? 1u<<code : code==5 || code==6 ? 1u<<(code-1) : 0;
        if (!wopcm || mb<=wopcm) return 0;
        uint64_t end=start+(uint64_t(mb-wopcm)<<20);
        if (end>UINT64_MAX-bar) return 0;
        psmi&=~63ull;
        if (psmi>=bar+start && psmi-bar<end) end=psmi-bar;
        return end>start && end<=length ? end : 0;
    }
    bool present(const GOP &g, uint64_t entry, const XeMMIO &io) const {
        if (!gsm || (uintptr_t(gsm)&7) || (g.surface&4095) ||
            uint64_t(g.surface)+GOP::bytes>(1ull<<32) || (entry&3)!=3) return false;
        uint64_t dpa=entry&mask, end=limit(io);
        if (dpa<start || dpa>end || GOP::bytes>end-dpa) return false;
        // Compare all attributes too, including DM, Present and PAT.
        for (uint64_t off=0;off<GOP::bytes;off+=4096)
            if (gsm[(g.surface+off)>>12]!=entry+off) return false;
        return true;
    }
    // Stable wire values for XeFramebufferDiag.gop_reject_reason.
    enum class Reject : uint32_t { None=0, Probe=1, Linear=2, FixedRefresh=3, Mapping=4, Drift=5 };
    template<class Report>
    Reject adopt(const XeMMIO &io, GOP &g, uint64_t &entry, Report report) const {
        bool stable=GOP::probe(DisplayRead::from(io),g);
        entry=first(g);
        report(false);
        if (!stable) return Reject::Probe;
        if (!g.linear()) return Reject::Linear;
        if (!GOP::fixedRefresh(io)) return Reject::FixedRefresh;
        report(true);
        if (!present(g,entry,io)) return Reject::Mapping;
        if (io.read(0x7019c)!=g.surface || io.read(0x701ac)!=g.live) return Reject::Drift;
        return Reject::None;
    }
    template<class Memory>
    Memory *range(Memory *mem, const XeMMIO &io, const GOP &boot, uint64_t entry, unsigned id) const {
        GOP g{};
        if (!mem || !GOP::probe(DisplayRead::from(io),g) || !g.linear(id) ||
            g.surface!=boot.surface || g.link()!=boot.link() || !present(g,entry,io) ||
            io.read(0x7019c)!=g.surface || io.read(0x701ac)!=g.live) return nullptr;
        return Memory::withSubRange(mem,entry&mask,GOP::bytes);
    }
};
}
