// SPDX-License-Identifier: MIT
#include "Reserve.hpp"
#if !defined(KERNEL) || XE_ALLOW_LIVE_HW_START
namespace xe::mtl {
bool ReservationOwner::XeReserveMTL7D55V1(Apertures a, Allocator m, uint32_t pci, uint16_t command,
                                         uint32_t base, uint32_t length, Block surface,
                                         const uint8_t *css, unsigned n) {
    if (bars.close || !a.map || !a.map2 || !a.close || !m.alloc || !m.drop ||
        pci!=0x7d558086 || command==0xffff || (command&6)!=6 || !css || n<512 || n>offset[CT] ||
        !surface.ref || !pte(surface.pa,2) || surface.length<pixelBytes ||
        surface.pa+pixelBytes>(1ull<<46) || base<0x400000 || (base&65535) ||
        length<offset[Count] || uint64_t(base)+length>(1ull<<32)) return false;
    bars=a;
    memory=m;
    volatile uint64_t *gsm=nullptr;
    // close is required even on a partially mapped BAR.
    if (!bars.map(a.ctx,io,gsm) || !gsm || !pciReady(pci,command,bars.map2(a.ctx))) {
        release();
        return false;
    }
    window={gsm+base/page,base,length};
    for (unsigned i=0;i<offset[Count]/page;i++) {
        if (window.gsm[i]) { release(); return false; }
    }
    unsigned capacity=(n+page-1)&~(page-1);
    copy=m.alloc(m.ctx,capacity);
    if (!copy.ref || !copy.cpu || copy.length<capacity) { release(); return false; }
    __builtin_memcpy(copy.cpu,css,n);
    Firmware fw{};
    if (!parseFirmware(static_cast<const uint8_t *>(copy.cpu),n,false,fw) || fw.version!=0x463500) {
        release();
        return false;
    }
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
