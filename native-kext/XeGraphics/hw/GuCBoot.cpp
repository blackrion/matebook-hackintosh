// SPDX-License-Identifier: MIT
#include "GuCBoot.hpp"
namespace xe::mtl {
bool GuCBoot::reserve(Slot s, unsigned bytes) {
    auto &b=blocks[s];
    b=memory.alloc(memory.ctx,bytes);
    if (!b.ref || !b.cpu || (uintptr_t(b.cpu)&4095) || b.length<bytes ||
        !pte(b.pa,3) || b.pa+bytes>(1ull<<48)) return false;
    b.length=bytes;
    __builtin_memset(b.cpu,0,bytes);
    return true;
}
bool GuCBoot::acquire(XeMMIO mmio, Allocator allocator, Window w, Block pixels,
                      const uint8_t *css, unsigned bytes, uint8_t rev, Boot &out) {
    Firmware fw{};
    if (memory.alloc || !mmio.load || !mmio.store || !mmio.delayUS || !w.valid() ||
        !allocator.alloc || !allocator.drop || bytes>offset[CT] ||
        !parseFirmware(css,bytes,false,fw) || fw.version!=0x463500) return false;
    __builtin_memcpy(&priv,css+120,4);
    unsigned size=privateOffset+((priv+4095)&~4095u)+contextBytes+2*page;
    if (size>offset[Render]-offset[ADS]) return false;
    io=mmio;
    memory=allocator;
    window=w;
    revision=rev;
    upload=fw.upload;
    if (!reserve(ADS,size) || !reserve(Render,ringBytes+contextBytes) ||
        !reserve(Compute,ringBytes+contextBytes) || !reserve(DPT,dptBytes) ||
        !reserve(StampPage,page) || !tile4(blocks[DPT],pixels,11520) ||
        !ads(blocks[ADS],w.address(ADS),priv,w.address(ADS)+size-contextBytes-2*page)) {
        release();
        return false;
    }
    out={css,bytes,w.address(CSS),w.address(Render)+ringBytes,w.address(CT),nullptr,
         [](void *p){ static_cast<GuCBoot *>(p)->stop(); },this,w.address(Compute)+ringBytes,
         [](void *p,uint64_t r){ return static_cast<GuCBoot *>(p)->prepare(r); },
         [](void *p){ return static_cast<GuCBoot *>(p)->stop(); }};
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
    uint32_t render=0,compute=0;
    if (active || unsafe || !blocks[CSS].ref || !blocks[CT].ref ||
        !lrc(blocks[Render],window.address(Render),pml4,0,0,0,render) ||
        !lrc(blocks[Compute],window.address(Compute),pml4,4,0,0,compute)) return false;
    Forcewake wake(io);
    if (!wake.acquire(0)) return false;
    bool ok=reset(io);
    unsigned i=CSS;
    while (ok && i<Count) {
        ok=window.change(Slot(i),blocks[i],true);
        if (ok) ++i;
    }
    if (ok) ok=parameters(io,upload,window.address(ADS),revision,
                          window.address(ADS)+uint32_t(blocks[ADS].length)-2*page);
    if (!ok) {
        while (i>CSS) { --i; if (!window.change(Slot(i),blocks[i],false)) unsafe=true; }
        io.write(0xcee8,1);
        if (!wake.release(0)) unsafe=true;
        return false;
    }
    if (!wake.release(0)) { unsafe=true; return false; }
    tail=0;
    __atomic_store_n(static_cast<uint32_t *>(blocks[StampPage].cpu)+16,0,__ATOMIC_RELEASE);
    root=pml4;
    active=true;
    return true;
}
// xe_core.cpp jobPost. Only emit a kernel-owned stamp, never execute user dwords.
uint64_t GuCBoot::stage(uint64_t pml4, uint64_t token) {
    if (!active || unsafe || root!=pml4 || !token || token>UINT32_MAX) return 0;
    auto ring=static_cast<uint32_t *>(blocks[Render].cpu);
    uint32_t packet[]={0x04000001,0x10400002,window.address(StampPage)+64,0,
                       uint32_t(token),0x01000000,0x02800000,0};
    __builtin_memcpy(ring+tail/4,packet,sizeof(packet));
    tail=(tail+sizeof(packet))%ringBytes;
    __atomic_store_n(ring+(ringBytes+page)/4+7,tail,__ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1000000;
}
bool GuCBoot::stop() {
    if (unsafe || !active) return !unsafe;
    // Do not unpin DMA targets or the live plane on a failed reset.
    Forcewake wake(io);
    if (!wake.acquire(0)) { unsafe=true; return false; }
    const auto live=io.read(0x701ac);
    const auto surface=io.read(0x7019c);
    unsafe=!reset(io) || live==window.address(DPT) || live==~0u ||
           surface==window.address(DPT) || surface==~0u;
    if (unsafe) { wake.release(0); return false; }
    for (unsigned i=Count;i>CSS;--i)
        if (!window.change(Slot(i-1),blocks[i-1],false)) unsafe=true;
    io.write(0xcee8,1);
    if (!wake.release(0)) unsafe=true;
    active=false;
    return !unsafe;
}
bool GuCBoot::release() {
    if (unsafe || active || blocks[CSS].ref || blocks[CT].ref) return false;
    for (unsigned i=Count;i>ADS;--i) {
        auto &b=blocks[i-1];
        if (b.ref) memory.drop(memory.ctx,b);
        b={};
    }
    memory={};
    window={};
    tail=0;
    return true;
}
}
