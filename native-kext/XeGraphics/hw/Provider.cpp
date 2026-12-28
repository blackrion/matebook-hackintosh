// SPDX-License-Identifier: MIT
#if defined(KERNEL) && XE_ALLOW_LIVE_HW_START
#include "Private.hpp"
#include <IOKit/IOLib.h>
#include "Platform.hpp"
#include "Reserve.hpp"
#include "Binding.hpp"
#include "Takeover.hpp"
#include "ScanoutPin.hpp"
namespace xe {
struct Provider {
    Block pixels[3]{};
    IOAccelResource2 *displayResource[3]{};
    unsigned target=3;
    ScanoutPin *pending=nullptr;
    DptPool *pool=nullptr;
    static DptPool *acquire(void *ctx) {
        auto &p=get(ctx);
        for (auto r:p.displayResource) if (r) return nullptr;
        if (!p.pool) p.pool=p.owner.boot.leaseSurfaces();
        return p.pool;
    }
    IOFramebuffer *fb=nullptr;
    IOGraphicsAccelerator2 *gpu=nullptr;
    IORangeAllocator *ranges[2]{};
    bool enabled=true;
    uint64_t staged=0, retired=0;
    static Provider &get(void *p) { return *static_cast<Provider *>(p); }
    KernelMemory memory{};
    mtl::ReservationOwner owner;
    PCIBinding binding;
    ~Provider() {
        ScanoutPin::drop(pending);
        owner.release();
        for (auto r:ranges) if (r) r->release();
        for (auto &b:pixels) delete static_cast<DMAStorage *>(b.ref);
    }
};
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
bool XeAcquireMTL7D55V1(IOService *service, IOService *client, Platform &out) {
    auto pci=OSDynamicCast(IOPCIDevice,service);
    if (!pci || !out.diag || !Bar0::matches(service) || out.release) return false;
    auto p=new Provider;
    if (!p) return false;
    static const uint8_t css[]={
#include "../../build/mtl_css.inc"
    };
    static_assert(sizeof(css)==320320);
    p->owner.boot.diag=out.diag;
    p->owner.boot.service=client;
    p->owner.boot.nub=pci;
    auto &hw=p->binding;
    GOP snapshot{};
    auto &diag=*out.diag;
    diag.mark(Diagnostic::PCI);
    if (!hw.probe(pci,client,diag.pci)) { delete p; return false; }
    diag.gmd=hw.io.read(0xd8c);
    Diagnostic::publish(diag,client,pci);
    if (diag.gmd==~0u) { delete p; return false; }
    diag.mark(Diagnostic::GOPProbe);
    if (!GOP::probe(DisplayRead::from(hw.io),snapshot)) {
        delete p;
        return false;
    }
    mtl::Takeover layout;
    if (!out.connect(pci,client,hw.io)) { delete p; return false; }
    if (!(diag.pci.before&3)) diag.pci.before=out.display.initialPMCSR;
    diag.mark(Diagnostic::GGTT);
    GOPMemory memory{hw.bar.gsm(),hw.bar2->getPhysicalAddress(),hw.bar2->getLength()};
    IOLog("XeGFX: gmd=0x%x GOP=0x%x scan\n",diag.gmd,snapshot.surface);
    bool chosen=layout.choose(snapshot,memory,hw.io);
    diag.record(layout.scan);
    IOLog("XeGFX: ggtt_base=0x%x present=%u invalid=%u ok=%u\n",
          diag.ggttBase,diag.validPresent,diag.invalidHigh,unsigned(chosen));
    if (!chosen || (layout.entry&GOPMemory::mask)!=out.display.gopDpa) {
        delete p; return false;
    }
    p->memory.provider=pci;
    p->fb=out.display.fb;
    p->gpu=OSDynamicCast(IOGraphicsAccelerator2,client);
    for (auto &b:p->pixels) {
        b=DMAStorage::allocate(mtl::pixelBytes,CacheMode::Default,true);
        if (!p->gpu || !b.ref) { delete p; return false; }
        __builtin_memset(b.cpu,0,mtl::pixelBytes);
    }
    IOLog("XeGFX: scanout DMA ready\n");
    for (unsigned i=0;i<2;++i) {
        auto r=IORangeAllocator::withRange(0,4096,16,IORangeAllocator::kLocking);
        if (!r) { delete p; return false; }
        p->ranges[i]=r;
        r->deallocate(i?0x80000000:0x10000,i?0x70000000:0x7fff0000);
    }
    diag.mark(Diagnostic::GOPProbe);
    GOP check{};
    if (!GOP::probe(DisplayRead::from(hw.io),check) ||
        !check.sameScanout(snapshot)) { delete p; return false; }
    diag.mark(Diagnostic::GGTT);
    if (!memory.present(check,layout.entry,hw.io)) { diag.ggtt=false; delete p; return false; }
    diag.mark(Diagnostic::PCI);
    bool enabled=hw.enableDMA();
    auto command=diag.pci.command=pci->configRead16(kIOPCIConfigCommand);
    if (!enabled || command==0xffff || (command&6)!=6) { delete p; return false; }
    diag.mark(Diagnostic::GGTT);
    mtl::Apertures bars{&hw,[](void *ctx,XeMMIO &io,volatile uint64_t *&gsm) {
        auto &b=*static_cast<PCIBinding *>(ctx);
        io=b.io;
        gsm=b.bar.gsm();
        return gsm!=nullptr;
    },[](void *ctx)->uint64_t {
        return static_cast<PCIBinding *>(ctx)->bar2->getLength();
    },[](void *) { /* PCIBinding outlives ReservationOwner. */ }};
    layout.window.pageOf=DMAStorage::page;
    auto storage=p->memory.allocator();
    storage.alloc=[](void *,unsigned bytes,CacheMode cache) { return DMAStorage::allocate(bytes,cache,true); };
    auto start=mach_absolute_time();
    auto elapsed=[&] {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time()-start,&ns);
        return unsigned(ns/1000);
    };
    IOLog("XeGFX: reserve GGTT + ADS\n");
    if (!p->owner.XeReserveMTL7D55V1(bars,storage,pci->configRead32(kIOPCIConfigVendorID),
            command,layout,p->pixels[0],css,sizeof(css))) { delete p; return false; }
    IOLog("XeGFX: GGTT verified us=%u\n",elapsed());
    if (!p->owner.XeAcquireMTL7D55V1(pci->configRead8(8),out.image)) { delete p; return false; }
    IOLog("XeGFX: ADS ready us=%u\n",elapsed());
    if (!p->owner.boot.addSurface(p->pixels[1]) || !p->owner.boot.addSurface(p->pixels[2]) ||
        !p->owner.boot.protect(snapshot,memory,layout.entry) || !p->owner.boot.power(out.power)) { delete p; return false; }
    IOLog("XeGFX: DPT ready us=%u\n",elapsed());
    auto &family=out.family;
    family.ctx=p;
    family.hardware=p;
    family.scanout=[](void *b){ return Provider::get(b).owner.boot.scanout(); };
    family.stage=[](void *b,const IOMemoryDescriptor *backing,uint64_t root,uint64_t token,const Family::Offer &offer){
        auto &p=Provider::get(b);
        if (!root || !token) return uint64_t(0);
        // A timestamp for an unrelated compute buffer never authorizes a flip.
        unsigned i=0;
        while (i<3 && static_cast<DMAStorage *>(p.pixels[i].ref)->buffer!=backing) ++i;
        ScanoutPin *next=nullptr;
        if (i==3 && offer.key.id && offer.key.fence && offer.owner && offer.memory==backing)
            next=new ScanoutPin(offer,token);
        ScanoutPin::drop(__atomic_exchange_n(&p.pending,next,__ATOMIC_ACQ_REL));
        __atomic_store_n(&p.target,i,__ATOMIC_RELEASE);
        __atomic_store_n(&p.staged,(i<3 || next) ? token:0,__ATOMIC_RELEASE);
        return uint64_t(1);
    };
    // 25G342 Resource2::map publishes the selected IOAccelMemory at +0x70.
    // Only accept an entire descriptor owned by our SysMemory subclass.
    family.resolve=[](void *,IOAccelShared2 *shared,IOAccelResource2 *r,Family::Range &range) {
        if (!shared || !r) return false;
        auto bytes=reinterpret_cast<const uint8_t *>(r);
        IOAccelMemoryMap *map=nullptr;
        __builtin_memcpy(&map,bytes+0x40,sizeof(map));
        if (!map && r->map()) __builtin_memcpy(&map,bytes+0x40,sizeof(map));
        IOAccelMemory *memory=nullptr;
        __builtin_memcpy(&memory,bytes+0x70,sizeof(memory));
        if (!map || !memory || !memory->metaCast("XeSysMemory")) return false;
        IOMemoryDescriptor *d=nullptr;
        __builtin_memcpy(&d,reinterpret_cast<const uint8_t *>(memory)+0xd0,sizeof(d));
        uint64_t n=0;
        __builtin_memcpy(&n,bytes+0xc8,sizeof(n));
        if (!d || !n || n>32*1024*1024 || (n&4095) || d->getLength()!=n) return false;
        range={nullptr,d,map->getGPUVirtualAddress(),unsigned(n)};
        return range.va!=0;
    };
    // Called from the actual Family2 PTE commit, after resource->map
    // (0x26e28) and VA assignment (0x52666). Never infer ownership from VA.
    out.commitScanout=[](void *ctx,KernelScanout &scan,AddressSpace &space,IOAccelMemoryMap *map,uint64_t va) {
        auto &p=Provider::get(ctx);
        for (unsigned i=0;i<3;++i) {
            auto r=p.displayResource[i];
            if (!r) continue;
            auto read=[](const void *object,unsigned offset) {
                void *ptr;
                __builtin_memcpy(&ptr,static_cast<const uint8_t *>(object)+offset,sizeof(ptr));
                return ptr;
            };
            if (read(r,0x40)!=map) continue;
            auto sys=read(r,0x88);
            auto &pixels=p.pixels[i];
            auto storage=static_cast<DMAStorage *>(pixels.ref);
            uint64_t bytes;
            __builtin_memcpy(&bytes,reinterpret_cast<const uint8_t *>(r)+0xc8,sizeof(bytes));
            if (!sys || sys!=read(r,0x70) || sys!=read(map,0x18) ||
                read(sys,0xd0)!=storage->buffer || bytes!=pixels.length || bytes!=mtl::pixelBytes)
                return false;
            return scan.commit(space,map,va,unsigned(bytes),[&](unsigned n){ return DMAStorage::page(pixels,n); });
        }
        return false;
    };
    family.framebuffer=[](void *ctx,IOFramebuffer *fb,IOAccelResource2 *r)->IOAccelSysMemory * {
        auto &p=Provider::get(ctx);
        if (!r || fb!=p.fb || p.pool) return nullptr;
        unsigned i=0;
        while (i<3 && p.displayResource[i]) ++i;
        if (i==3) return nullptr;
        auto buffer=static_cast<DMAStorage *>(p.pixels[i].ref)->buffer;
        auto sys=IOAccelSysMemory::withMemoryDescriptor(p.gpu,r,buffer);
        if (sys) p.displayResource[i]=r;
        return sys;
    };
    family.destroy=[](void *ctx,IOFramebuffer *fb,IOAccelResource2 *r){
        auto &p=Provider::get(ctx);
        if (p.fb==fb) for (auto &item:p.displayResource) if (item==r) item=nullptr;
    };
    family.mode=[](void *ctx,bool on){ __atomic_store_n(&Provider::get(ctx).enabled,on,__ATOMIC_RELEASE); };
    family.decode=[](void *ctx,IOAccelDisplayPipeTransaction2 *t,void *r,Flip &f,Family::Transfer &transfer){
        auto &p=Provider::get(ctx);
        if (!t || !__atomic_load_n(&p.enabled,__ATOMIC_ACQUIRE)) return false;
        f.fence=__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE);
        auto i=__atomic_load_n(&p.target,__ATOMIC_ACQUIRE);
        if (!r) {
            if (i!=3 || !f.fence || f.fence<=__atomic_load_n(&p.retired,__ATOMIC_ACQUIRE)) return false;
            for (auto item:p.displayResource) if (item) return false;
            auto scan=__atomic_exchange_n(&p.pending,nullptr,__ATOMIC_ACQ_REL);
            if (!scan) return false;
            transfer.pages={scan,ScanoutPin::pin,ScanoutPin::page,ScanoutPin::drop};
            if (scan->fence!=f.fence || f.fence!=__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE)) return false;
            transfer.offer=scan->offer;
            transfer.provider=ctx;
            transfer.acquire=Provider::acquire;
            return true;
        }
        if (i>=3 || p.displayResource[i]!=r) return false;
        f.ggtt=p.owner.boot.scanout(i);
        return f.ggtt && f.fence && f.fence>__atomic_load_n(&p.retired,__ATOMIC_ACQUIRE) &&
               f.fence==__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE);
    };
    out.transition=[](void *ctx,SleepPCI &pm,PCIState &state,bool on) {
        auto &p=Provider::get(ctx);
        auto wait=[](unsigned ms){ IOSleep(ms); };
        if (on) return pm.wake(p.binding.pci,state,wait);
        ScanoutPin::drop(__atomic_exchange_n(&p.pending,nullptr,__ATOMIC_ACQ_REL));
        __atomic_store_n(&p.staged,0,__ATOMIC_RELEASE);
        if (p.pool && p.pool->count()) { pm.error=SleepPCI::Drain; return false; }
        return pm.park(p.binding.pci,state,wait);
    };
    out.ranges[0]=p->ranges[0];
    out.ranges[1]=p->ranges[1];
    out.stamps=static_cast<DMAStorage *>(p->owner.boot.stamps().ref)->buffer;
    out.events={p,[](void *ctx)->uint64_t {
        auto b=static_cast<Provider *>(ctx)->owner.boot.stamps();
        return __atomic_load_n(static_cast<uint32_t *>(b.cpu)+16,__ATOMIC_ACQUIRE);
    },[](void *ctx,uint64_t token) {
        __atomic_store_n(&Provider::get(ctx).retired,token,__ATOMIC_RELEASE);
    },nullptr};
    out.events.media=[](void *ctx){ return Provider::get(ctx).owner.boot.mediaIRQ(); };
    out.pin=[](void *ctx,Block b,uint32_t a){ return static_cast<Provider *>(ctx)->owner.boot.pin(b,a); };
    out.unpin=[](void *ctx,Block b,uint32_t a){ static_cast<Provider *>(ctx)->owner.boot.unpin(b,a); };
    out.release=[](void *ctx){
        auto provider=static_cast<Provider *>(ctx);
        auto &boot=provider->owner.boot;
        boot.diag=nullptr;
        boot.service=boot.nub=nullptr;
        if (!boot.quarantined()) delete provider;
    };
    return true;
}
#pragma clang diagnostic pop
}
#endif
