// SPDX-License-Identifier: MIT
#include "GuCBoot.hpp"
#include "../core/Cache.h"
#ifdef KERNEL
inline void *operator new(size_t,void *p) noexcept { return p; }
#else
#include <new>
#endif
namespace xe::mtl {
bool GuCBoot::reserve(Slot s, unsigned bytes) {
    auto &b=blocks[s];
    // Media 13.00 Wa_22016122933: both GPU mappings stay PAT2.
    // The CPU only initializes ADS before GuC DMA. Stream it through
    // one non-caching WC mapping. CT/SLPC are bidirectional and stay UC.
    auto cache=s==MediaADS ? CacheMode::WriteCombine :
               s==MediaCT ? CacheMode::Inhibit : CacheMode::Default;
    b=memory.alloc(memory.ctx,bytes,cache);
    if (!b.ref || !b.cpu || (uintptr_t(b.cpu)&4095) || b.length<bytes ||
        !pte(b.pa,3) || b.pa+bytes>(1ull<<48)) return false;
    b.length=bytes;
    // ads() clears the entire allocation, including the golden context.
    if (s!=ADS && s!=MediaADS) __builtin_memset(b.cpu,0,bytes);
    return true;
}
bool GuCBoot::addSurface(Block pixels) {
    if (active || unsafe || leased || surfaces>=3 || !blocks[DPT].cpu) return false;
    Block table=blocks[DPT];
    table.cpu=static_cast<uint8_t *>(table.cpu)+surfaces*65536;
    table.length=dptBytes;
    if (!tile4(table,pixels,11520,window.pageOf)) return false;
    ++surfaces;
    return true;
}
bool GuCBoot::acquire(XeMMIO mmio, Allocator allocator, Window w, Block pixels,
                      const uint8_t *css, unsigned bytes, uint8_t rev, Boot &out) {
    Firmware fw{};
    if (memory.alloc || !mmio.load || !mmio.store || !mmio.delayUS || !w.valid() ||
        !allocator.alloc || !allocator.drop || bytes>offset[CT] ||
        !parseFirmware(css,bytes,false,fw) || fw.version!=0x463500) return false;
    __builtin_memcpy(&priv,css+120,4);
    if (priv>offset[Render]-offset[ADS]) return false;
    unsigned size=privateOffset+((priv+4095)&~4095u)+goldenBytes+3*page;
    if (size>offset[Render]-offset[ADS]) return false;
    io=mmio;
    powerWake.bind(io);
    memory=allocator;
    surfaces=0;
    window=w;
    revision=rev;
    upload=fw.upload;
    if (!reserve(ADS,size) || !reserve(Render,ringBytes+contextBytes) ||
        !reserve(Compute,copyOffset+copyBytes) || !reserve(DPT,3*65536) ||
        !reserve(StampPage,page) || !reserve(MediaADS,size) ||
        !reserve(MediaCT,sizeof(CTMemory)+2*page) ||
        !reserve(PowerPages,2*page+Contexts::capacity*Contexts::stride) || !addSurface(pixels) ||
        !ads(blocks[MediaADS],w.address(MediaADS),priv,w.address(MediaADS)+size-goldenBytes-3*page) ||
        !ads(blocks[ADS],w.address(ADS),priv,w.address(ADS)+size-goldenBytes-3*page)) {
        release();
        return false;
    }
    // Family2 index zero is a linear framebuffer when written by the CPU.
    // Alias its existing pinned pages, never the padded Tile4 page table.
    blocks[Linear]=pixels;
    blocks[Linear].length=pixelBytes;
    // GT1 only serves GuC power management. Do not advertise render/compute LRCs.
    auto &media=*static_cast<AdsBlob *>(blocks[MediaADS].cpu);
    __builtin_memset(media.info.map,32,sizeof(media.info.map));
    __builtin_memset(media.info.masks,0,sizeof(media.info.masks));
    __builtin_memset(media.header.golden,0,sizeof(media.header.golden));
    __builtin_memset(media.header.engineSize,0,sizeof(media.header.engineSize));
    // Drain write-combining buffers before publishing the image.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    out={css,bytes,w.address(CSS),w.address(Render)+ringBytes,w.address(CT),nullptr,
         [](void *p){ static_cast<GuCBoot *>(p)->stop(); },this,w.address(Compute)+ringBytes,
         [](void *p,uint64_t r){ return static_cast<GuCBoot *>(p)->prepare(r); },
         [](void *p){ return static_cast<GuCBoot *>(p)->stop(); },&primary,w.address(Compute)+copyOffset+ringBytes};
    clients.bind(io,static_cast<uint8_t *>(blocks[PowerPages].cpu)+2*page,
                 w.address(PowerPages)+2*page,blocks[StampPage].cpu,w.address(StampPage));
    out.clients=&clients;
    return true;
}
bool GuCBoot::pin(Block b, uint32_t a) {
    Slot s=a==window.address(CSS)?CSS:CT;
    if (!memory.alloc || a!=window.address(s) || !b.ref || !b.cpu || blocks[s].ref ||
        !b.length || (b.length&4095) || b.length>offset[s+1]-offset[s]) return false;
    blocks[s]=b;
    return true;
}
void GuCBoot::unpin(Block b, uint32_t a) {
    Slot s=a==window.address(CSS)?CSS:CT;
    if (unsafe || active || a!=window.address(s) || b.ref!=blocks[s].ref) return;
    blocks[s]={};
}
bool GuCBoot::prepare(uint64_t pml4) {
    if (original.strideBlocks()) {
        GOP current{};
        if (!GOP::probe(DisplayRead::from(io),current) ||
            !current.sameScanout(original) ||
            !backing.present(original,originalPte,io)) return false;
    }
    uint32_t render=0,compute=0,copy=0;
    Block blit=blocks[Compute];
    if (!blit.cpu || blit.length<copyOffset+copyBytes) return false;
    blit.cpu=static_cast<uint8_t *>(blit.cpu)+copyOffset;
    blit.length=copyBytes;
    if (active || unsafe || !blocks[CSS].ref || !blocks[CT].ref ||
        !lrc(blocks[Render],window.address(Render),pml4,0,0,0,render) ||
        !lrc(blocks[Compute],window.address(Compute),pml4,4,0,0,compute) ||
        !lrc(blit,window.address(Compute)+copyOffset,pml4,3,0,0,copy)) return false;
    Forcewake wake(io);
    if (diag) { diag->fw[0]=false; diag->fw[1]=false; diag->guc=0; }
    checkpoint(Diagnostic::Force);
    if (!wake.acquire(0)) return false;
    if (diag) { diag->fw[0]=true; diag->guc=1; }
    checkpoint(Diagnostic::GuC);
    bool ok=reset(io);
    if (ok) {
        uint32_t geometry=io.read(0x913c), computeMask=io.read(0x9144);
        ok=geometry!=~0u && computeMask!=~0u;
        if (ok) {
            adsRegsets(blocks[ADS],window.address(ADS),geometry|computeMask);
            xeFlushLines(blocks[ADS].cpu,privateOffset);
            xeFlushFence();
        }
    }
    unsigned i=CSS;
    while (ok && i<Count) {
        ok=window.change(Slot(i),blocks[i],true);
        if (ok) ++i;
    }
    if (ok) ok=parameters(io,upload,window.address(ADS),revision,
                          window.address(ADS)+uint32_t(blocks[ADS].length)-3*page);
    if (diag) diag->gt[0].capture(io);
    if (!ok) {
        while (i>CSS) { --i; if (!window.change(Slot(i),blocks[i],false)) unsafe=true; }
        io.write(0xcee8,1);
        if (!wake.release(0)) unsafe=true;
        return false;
    }
    if (!wake.release(0)) { unsafe=true; return false; }
    for (auto &tail:tails) tail=0;
    for (unsigned lane=0;lane<3;lane++)
        __atomic_store_n(static_cast<uint32_t *>(blocks[StampPage].cpu)+tokenOffset(Recovery::Engine(lane))/4,0,__ATOMIC_RELEASE);
    root=pml4;
    active=true;
    return true;
}
// xe_core.cpp jobPost. Only emit a kernel-owned stamp, never execute user dwords.
uint64_t GuCBoot::stage(uint64_t pml4,uint64_t token,Recovery::Engine engine) {
    if (engine>=Recovery::Engines || !active || unsafe || root!=pml4 || !token || token>UINT32_MAX) return 0;
    auto &tail=tails[engine];
    auto ring=static_cast<uint32_t *>(blocks[engine==Recovery::RCS0 ? Render:Compute].cpu);
    if (engine==Recovery::BCS0) ring+=copyOffset/4;
    uint32_t packet[]={0x04000001,0x10400002,window.address(StampPage)+tokenOffset(engine),0,
                       uint32_t(token),0x01000000,0x02800000,0};
    __builtin_memcpy(ring+tail/4,packet,sizeof(packet));
    tail=(tail+sizeof(packet))%ringBytes;
    __atomic_store_n(ring+(ringBytes+page)/4+7,tail,__ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1000000;
}
bool GuCBoot::protect(const GOP &g, GOPMemory mapping, uint64_t entry) {
    if (!memory.alloc || active || !g.startup() ||
        (window.base<uint64_t(g.surface)+GOP::bytes && g.surface<uint64_t(window.base)+window.bytes) ||
        !mapping.present(g,entry,io)) return false;
    color=io.read(0x701cc);
    if (color==~0u) return false;
    original=g;
    backing=mapping;
    originalPte=entry;
    return true;
}
bool GuCBoot::handBack() {
    if (!original.strideBlocks()) return true;
    auto target=io.read(0x7019c), live=io.read(0x701ac);
    if (target==original.surface && live==target)
        return !leased || dynamic.handBack(target,live);
    bool ours=target==window.address(Linear),known=live==original.surface || live==window.address(Linear);
    for (unsigned i=0;i<surfaces;i++) {
        ours|=target==window.address(DPT)+i*65536;
        known|=live==window.address(DPT)+i*65536;
    }
    if (!ours || !known || !backing.present(original,originalPte,io) ||
        io.read(0x60000)!=original.h || io.read(0x6000c)!=original.v ||
        io.read(0x70008)!=original.conf || io.read(0x60400)!=original.ddi) return false;
    io.write(0x70188,original.strideBlocks());
    io.write(0x70190,original.size);
    io.write(0x7018c,original.pos);
    io.write(0x701a4,original.offset);
    io.write(0x701cc,color);
    io.write(0x70180,original.ctl);
    io.write(0x7019c,original.surface);
    return io.read(0x7019c)==original.surface && io.poll(0x701ac,~0u,original.surface,50000) &&
           (!leased || dynamic.handBack(original.surface,original.surface));
}
bool GuCBoot::stop() {
    if (unsafe || !active) return !unsafe;
    if (!stopMedia()) { unsafe=true; return false; }
    // Do not unpin DMA targets or the live plane on a failed reset.
    Forcewake wake(io);
    if (!wake.acquire(0)) { unsafe=true; return false; }
    bool restored=handBack();
    const auto live=io.read(0x701ac);
    const auto surface=io.read(0x7019c);
    unsafe=!reset(io) || !restored || live==~0u || surface==~0u;
    unsafe|=surface==window.address(Linear) || live==window.address(Linear);
    for (unsigned i=0;i<surfaces;i++)
        unsafe|=live==window.address(DPT)+i*65536 || surface==window.address(DPT)+i*65536;
    if (unsafe) { wake.release(0); return false; }
    for (unsigned i=Count;i>CSS;--i)
        if (!window.change(Slot(i-1),blocks[i-1],false)) unsafe=true;
    io.write(0xcee8,1);
    if (!wake.release(0) || !wake.released() || !powerWake.released()) unsafe=true;
    clients.park();
    active=false;
    return !unsafe;
}
bool GuCBoot::release() {
    if (unsafe || active || blocks[CSS].ref || blocks[CT].ref || !dynamic.detach()) return false;
    leased=false;
    blocks[Linear]={}; // borrowed, lifetime belongs to Provider
    for (unsigned i=Linear;i>ADS;--i) {
        auto &b=blocks[i-1];
        if (b.ref) memory.drop(memory.ctx,b);
        b={};
    }
    // Reconstruct in place. A temporary Contexts exceeds the kernel stack.
    clients.~Contexts();
    new (&clients) Contexts;
    memory={};
    window={};
    original={};
    backing={};
    originalPte=0;
    for (auto &tail:tails) tail=0;
    return true;
}
}
