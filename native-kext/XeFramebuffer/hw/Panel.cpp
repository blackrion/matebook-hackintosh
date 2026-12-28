// SPDX-License-Identifier: MIT
#include "Panel.hpp"
#include "GOP.hpp"
#include "../core/FbCounters.hpp"

namespace xe {
// IntelXeFB/IntelXeFB.cpp PLANE_* and IntelXeLink.cpp TRANS_*.
// IntelXeBpc10.hpp Pipe A, IntelXePsr.hpp EDP_PSR2_CTL,
// IntelXeFB.cpp fbcActive. Never change compression under a live plane.
static constexpr uint32_t ctl=0x70180, stride=0x70188, pos=0x7018c, size=0x70190,
    surf=0x7019c, offset=0x701a4, live=0x701ac, color=0x701cc,
    trans=0x70008, count=0x70040, misc=0x70030, ddi=0x60400, msa=0x60410,
    psr=0x60800, psr2=0x60900, fbc=0x43208, htotal=0x60000, vtotal=0x6000c, iir=0x44408;
static constexpr uint32_t enable=1u<<31;

// Pipe A PSR2 must already have sink/ALPM and selective update configured.
// DC_STATE_EN bits 1:0 are an allow mask, never residency evidence.
static constexpr uint32_t dc = 0x45504, status2 = 0x60940, otherDC = (1u<<30) | 8;
Panel::FBC Panel::compression() {
    auto status = io.read(fbc);
    if (status == ~0u) return FBC::NeedsValidation;
    if (status&enable) {
        fbCounters.add(FbCounters::fbc_active);
        return FBC::Active;
    }
    return (io.read(misc)&0xfc) == 0x20 ? FBC::Blocked10Bit : FBC::NeedsValidation;
}
bool Panel::activity() {
    if (dcRequest) {
        auto v = io.read(dc);
        if ((v & otherDC) || ((v & 3) && (v & 3) != dcRequest)) return false;
        if (v & 3) io.write(dc, v & ~3u);
        if (io.read(dc) & (otherDC|3)) return false;
        dcRequest = 0;
    }
    if (requested) {
        auto v = io.read(psr2);
        if (v == ~0u) return false;
        if (v & enable) io.write(psr2, v & ~enable);
        if (io.read(psr2)!=(v&~enable)) return false;
        // Keep ownership across a timeout. A retry must prove idle before
        // another plane, modeset or power transaction can touch the pipe.
        if (!io.poll(status2,0xf0000000,0,100)) { ++exitTimeouts; return false; }
        requested = entered = false;
    }
    // FBC is incompatible with this RGB10 mode. Do not toggle a foreign
    // compression buffer or restore stale ALPM/DC eligibility on wake.
    if (io.read(fbc)&enable) { ++compressionBlocks; return false; }
    return !((io.read(psr)|io.read(psr2))&enable) && !(io.read(status2)>>28);
}
bool Panel::idle(const IdleWindow &w) {
    if (pending || !w.psr2Ready || !w.sinkConfigured || !w.fencesDone || !w.clean ||
        !w.auxIdle || !w.fixedRefresh || !w.wakeBudget ||
        (w.dc && w.dc != 5 && w.dc != 6) || compression() != FBC::Blocked10Bit ||
        (io.read(psr)&enable) || (io.read(iir)&enable)) {
        activity();
        return false;
    }
    unsigned allow = w.dmcLoaded && w.watermarks && w.wellsReleased && w.dc ? w.dc-4 : 0;
    auto power = io.read(dc), control = io.read(psr2);
    if ((power & (otherDC|3)) != dcRequest || control == ~0u ||
        !!(control&enable) != requested || (dcRequest && dcRequest != allow)) {
        activity();
        return false;
    }
    if (!requested) {
        if (io.read(status2)>>28) return false;
        io.write(psr2, control | enable);
        requested = true;
        if (io.read(psr2) != (control | enable)) { activity(); return false; }
        return true;
    }
    unsigned state = io.read(status2)>>28;
    if (state != 3 && state != 7 && state != 8) {
        if (dcRequest || state == 15) { activity(); return false; }
        return true;
    }
    if (!entered) fbCounters.add(FbCounters::psr2_entries);
    entered = true;
    if (allow && !dcRequest) {
        dcRequest = allow;
        io.write(dc, power | allow);
        if (io.read(dc) != (power | allow)) { activity(); return false; }
    }
    return true;
}

void Panel::program(State s) {
    io.write(stride, s.stride & GOP::strideMask);
    io.write(size, s.size);
    io.write(pos, s.pos);
    io.write(offset, s.offset);
    io.write(color, s.color);
    io.write(ctl, s.ctl);
    io.write(surf, s.surface); // last write arms the double buffer
}

bool Panel::arm(uint32_t address, uint32_t pitch, bool dpt, uint32_t pixelKHz, unsigned hz, unsigned bpc) {
    if (!activity() || pending || !address || (address & 4095) || (pitch & 127) ||
        pitch < 2880*4 || pitch/128 > 4095) return false;
    // IntelXeFB.cpp packed path, PLANE_CHICKEN bit 19 disables DPT.
    if (dpt && (io.read(0x7026c)&(1u<<19))) return false;
    if (io.read(dc) & (otherDC|3)) return false;
    uint32_t h = io.read(htotal), v = io.read(vtotal);
    uint64_t total = uint64_t((h>>16)+1)*((v>>16)+1);
    uint64_t rate = uint64_t(pixelKHz)*1000000/total;
    uint32_t conf = io.read(trans);
    if ((h & 65535) != 2879 || (v & 65535) != 1919 || (h>>16) < 2880 ||
        (hz!=120 && hz!=60) || (v>>16)+1!=(hz==120 ? 2048u : 4096u) ||
        rate < hz*1000-500 || rate > hz*1000+500 ||
        conf == ~0u || (conf & 0xc0000000) != 0xc0000000 ||
        (bpc!=10 && bpc!=8) || GOP::link(io.read(ddi),io.read(misc))!=bpc ||
        (io.read(msa) & 0xee) != (bpc==10 ? 0x40u : 0x20u) ||
        ((io.read(psr)|io.read(psr2)|io.read(fbc)|io.read(iir)) & enable)) return false;
    // The cold-boot fixed-RR timing generator can remain enabled. Never
    // change VRR timing or introduce a variable refresh interval here.
    if (bpc==8) {
        if (hz!=120 || !dpt || pitch!=11520 || h!=((3249u<<16)|2879) ||
            !Scanout{1,0}.matches(v,io.read(ctl))) return false;
        if (!GOP::fixedRefresh(io)) return false;
    }
    saved = {io.read(ctl),io.read(stride),io.read(size),io.read(pos),
             io.read(offset),io.read(color),io.read(surf)};
    if (!(saved.ctl & enable) || saved.ctl == ~0u || saved.surface == ~0u ||
        saved.stride == ~0u || saved.size == ~0u || saved.pos == ~0u ||
        saved.offset == ~0u || saved.color == ~0u ||
        saved.surface != io.read(live) || saved.surface == address) return false;
    // IntelXeHdr.hpp: XRGB2101010 + RGBX order for R in low bits.
    // IntelXeUma.h: Tile4, sync only, DPT stride capped at next power
    // of two above 2880 * 4 / 128 tiles. Disable plane gamma and alpha.
    uint32_t tiles = pitch/128;
    if (dpt && tiles > 128) tiles = 128;
    frame = io.read(count);
    target = address;
    pending = true;
    restoring = false;
    // Preserve unrelated fields as in IntelXeUma::control and IntelXeHdr::applyPlaneCtlFormat.
    uint32_t keep = saved.ctl & ~((31u<<23) | (1u<<20) | (7u<<10) | (1u<<9));
    program({keep | Scanout{1,unsigned(bpc==10)}.plane() | (5u<<10),
             tiles, (1919u<<16)|2879, 0, 0, 1u<<13, address});
    return true;
}

// Direct linear GGTT is distinct from a Tile4 DPT base. Restrict this
// transition to the verified 8-bit fixed-refresh boot mode.
bool Panel::linear(uint32_t address,unsigned hz,bool &armed) {
    GOP g{};
    if (!address || (address&65535) || uint64_t(address)+GOP::bytes>(1ull<<32) ||
        pending || hz!=120 || !GOP::probe(DisplayRead::from(io),g) ||
        !g.native({1,0}) || g.link()!=8 || !GOP::fixedRefresh(io) ||
        (!g.linear() && ((g.ctl&((7u<<10)|(1u<<9)))!=(5u<<10) || g.strideBlocks()!=90)) ||
        (io.read(msa)&0xee)!=0x20 || (io.read(iir)&enable) || (io.read(dc)&(otherDC|3)))
        return false;
    armed=g.surface!=address;
    if (!armed) return g.linear();
    saved={g.ctl,g.stride,g.size,g.pos,g.offset,io.read(color),g.surface};
    if (saved.color==~0u || g.surface!=g.live || g.surface!=io.read(surf)) return false;
    frame=io.read(count);
    target=address;
    pending=true;
    restoring=false;
    program({g.ctl&~((7u<<10)|(1u<<9)),PanelMode::width*4/64,g.size,0,0,saved.color,address});
    return true;
}

Panel::Result Panel::vblank(bool expired) {
    if (!pending) return Result::Idle;
    uint32_t now = io.read(count);
    if (now != frame && io.read(live) == target && !(io.read(iir) & enable)) {
        pending = false;
        if (!restoring && (io.read(misc)&0xfc)==0x20) fbCounters.add(FbCounters::bpc10_active);
        return restoring ? Result::Restored : Result::Latched;
    }
    if (!expired && !(io.read(iir) & enable)) return Result::Pending;
    if (restoring) return Result::Fault; // quarantine both surfaces until reset
    restoring = true;
    target = saved.surface;
    frame = now;
    program(saved);
    return Result::Restoring;
}
}
