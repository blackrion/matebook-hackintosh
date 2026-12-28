// SPDX-License-Identifier: MIT
#include "Reserve.hpp"
#if !defined(KERNEL) || XE_ALLOW_LIVE_HW_START
namespace xe::mtl {
bool ReservationOwner::XeReserveMTL7D55V1(Apertures a, Allocator m, uint32_t pci, uint16_t command,
                                         const Takeover &layout, Block surface,
                                         const uint8_t *css, unsigned n) {
    const auto &w=layout.window;
    if (bars.close || !a.map || !a.map2 || !a.close || !m.alloc || !m.drop ||
        pci!=0x7d558086 || command==0xffff || (command&6)!=6 || !css || n<512 || n>offset[CT] ||
        !surface.ref || !pte(surface.pa,2) || surface.length<pixelBytes ||
        (w.pageOf ? surface.pa>=(1ull<<46) : surface.pa+pixelBytes>(1ull<<46)) || !w.valid() || w.bytes!=offset[Count] ||
        layout.first>(1ull<<32)-GOP::bytes || layout.end!=layout.first+GOP::bytes ||
        (layout.first&4095) || (layout.entry&3)!=3 ||
        (w.base<layout.end && layout.first<uint64_t(w.base)+w.bytes)) return false;
    bars=a;
    memory=m;
    volatile uint64_t *gsm=nullptr;
    // close is required even on a partially mapped BAR.
    if (!bars.map(a.ctx,io,gsm) || !gsm || !pciReady(pci,command,bars.map2(a.ctx))) {
        release();
        return false;
    }
    unsigned capacity=(n+page-1)&~(page-1);
    copy=m.alloc(m.ctx,capacity,CacheMode::Default);
    if (!copy.ref || !copy.cpu || copy.length<capacity) { release(); return false; }
    __builtin_memcpy(copy.cpu,css,n);
    Firmware fw{};
    if (!parseFirmware(static_cast<const uint8_t *>(copy.cpu),n,false,fw) || fw.version!=0x463500) {
        release();
        return false;
    }
    if (gsm+w.base/page!=w.gsm || !io.load || io.read(0x7019c)!=layout.first ||
        io.read(0x701ac)!=layout.first || gsm[layout.first/page]!=layout.entry) {
        release();
        return false;
    }
    GsmScan scan;
    scan.sample(w.gsm,w.base);
    if (boot.diag) boot.diag->record(scan);
    if (!scan.acceptable(*w.gsm,layout.entry&GOPMemory::mask)) { release(); return false; }
    window=w;
    // Keep the complete preflight and post-write readback. An already
    // empty range needs no stores, but must pass the same second scan.
    if (scan.changes || *window.gsm)
        for (unsigned i=0;i<GsmScan::pages;++i) window.gsm[i]=0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    // Drain posted BAR writes and verify every slot, including unused padding.
    for (unsigned i=0;i<GsmScan::pages;++i)
        if (window.gsm[i]) { release(); return false; }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (boot.diag) boot.diag->ggtt=true;
    bytes=n;
    pixels=surface;
    return true;
}
bool ReservationOwner::XeAcquireMTL7D55V1(uint8_t revision, Boot &out) {
    if (!bytes || acquired) return false;
    acquired=boot.acquire(io,memory,window,pixels,static_cast<const uint8_t *>(copy.cpu),bytes,revision,out);
    if (!acquired) release();
    return acquired;
}
bool ReservationOwner::release() {
    if (!boot.release()) return false;
    if (copy.ref) memory.drop(memory.ctx,copy);
    if (bars.close) bars.close(bars.ctx);
    copy={}; bars={}; memory={}; io={}; window={}; pixels={};
    bytes=0;
    acquired=false;
    return true;
}
}
#endif
