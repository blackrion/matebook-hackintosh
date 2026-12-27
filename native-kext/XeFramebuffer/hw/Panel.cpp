// SPDX-License-Identifier: MIT
#include "Panel.hpp"

namespace xe {
// IntelXeFB/IntelXeFB.cpp PLANE_* and IntelXeLink.cpp TRANS_*.
// IntelXeBpc10.hpp Pipe A, IntelXePsr.hpp EDP_PSR2_CTL,
// IntelXeFB.cpp fbcActive. Never change compression under a live plane.
static constexpr uint32_t ctl=0x70180, stride=0x70188, pos=0x7018c, size=0x70190,
    surf=0x7019c, offset=0x701a4, live=0x701ac, color=0x701cc,
    trans=0x70008, count=0x70040, misc=0x70030, ddi=0x60400, msa=0x60410,
    psr=0x60800, psr2=0x60900, fbc=0x43208, htotal=0x60000, vtotal=0x6000c, iir=0x44408;
static constexpr uint32_t enable=1u<<31;

void Panel::program(State s) {
    io.write(stride, s.stride);
    io.write(size, s.size);
    io.write(pos, s.pos);
    io.write(offset, s.offset);
    io.write(color, s.color);
    io.write(ctl, s.ctl);
    io.write(surf, s.surface); // last write arms the double buffer
}

bool Panel::arm(uint32_t address, uint32_t pitch, bool dpt, uint32_t pixelKHz) {
    if (pending || !address || (address & 4095) || (pitch & 127) ||
        pitch < 2880*4 || pitch/128 > 4095) return false;
    uint32_t h = io.read(htotal), v = io.read(vtotal);
    uint64_t total = uint64_t((h>>16)+1)*((v>>16)+1);
    uint64_t rate = uint64_t(pixelKHz)*1000000/total;
    uint32_t conf = io.read(trans);
    if ((h & 65535) != 2879 || (v & 65535) != 1919 || (h>>16) < 2880 ||
        (v>>16) < 1920 || rate < 119500 || rate > 120500 ||
        conf == ~0u || (conf & 0xc0000000) != 0xc0000000 ||
        (io.read(ddi) & 0xff70000e) != 0x8a100006 ||
        (io.read(msa) & 0xee) != 0x40 || (io.read(misc) & 0xfc) != 0x20 ||
        ((io.read(psr)|io.read(psr2)|io.read(fbc)|io.read(iir)) & enable)) return false;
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
    program({keep | (2u<<24) | (1u<<20) | (5u<<10),
             tiles, (1919u<<16)|2879, 0, 0, 1u<<13, address});
    return true;
}

Panel::Result Panel::vblank(bool expired) {
    if (!pending) return Result::Idle;
    uint32_t now = io.read(count);
    if (now != frame && io.read(live) == target && !(io.read(iir) & enable)) {
        pending = false;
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
