// SPDX-License-Identifier: MIT
#if defined(KERNEL) && XE_ALLOW_LIVE_HW_START
#include "Private.hpp"
#include "Platform.hpp"
#include "GuCBoot.hpp"
#include <IOKit/pci/IOPCIDevice.h>
namespace xe {
struct Provider {
    Reservation grant{};
    KernelMemory memory{};
    mtl::GuCBoot boot;
    IOMemoryMap *bar2=nullptr;
    ~Provider() {
        boot.release();
        if (bar2) bar2->release();
        if (grant.drop) grant.drop(grant.family.ctx);
    }
};
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
bool XeAcquireMTL7D55V1(IOService *service, Platform &out) {
    auto pci=OSDynamicCast(IOPCIDevice,service);
    if (!pci || !Bar0::matches(service) || out.release) return false;
    auto p=new Provider;
    if (!p) return false;
    auto &g=p->grant;
    // Only the boot owner can attest exclusive PCI, GGTT and DMA ownership.
    // Fail before MMIO even if the device is already powered by another driver.
    if (pci->callPlatformFunction("XeReserveMTL7D55V1",false,&g,nullptr,nullptr,nullptr)
        != kIOReturnSuccess) { p->grant={}; delete p; return false; }
    auto command=pci->configRead16(kIOPCIConfigCommand);
    p->memory.provider=pci;
    XeMMIO io{};
    if (!g.drop || !g.wake || !g.ranges[0] || !g.ranges[1] || !g.pixels.ref ||
        !g.family.resolve || !g.family.framebuffer || !g.family.destroy || !g.family.decode ||
        !g.family.signal || !g.family.mode || command==0xffff || (command&6)!=6 ||
        !p->memory.bar.attach(pci,io)) { delete p; return false; }
    // IntelXe/xe_probe.cpp: MTL LMEMBAR begins with 8 MiB GSM.
    p->bar2=pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2,kIOMapInhibitCache);
    if (!p->bar2 || !p->bar2->getVirtualAddress() || !mtl::pciReady(
        pci->configRead32(kIOPCIConfigVendorID),command,p->bar2->getLength())) {
        delete p; return false;
    }
    auto gsm=p->memory.bar.gsm();
    if (!gsm) { delete p; return false; }
    mtl::Window w{gsm+g.base/4096,g.base,g.length};
    if (!p->boot.acquire(io,p->memory.allocator(),w,g.pixels,g.css,g.bytes,
                         pci->configRead8(8),out.image)) { delete p; return false; }
    out.family=g.family;
    out.family.hardware=&p->boot;
    out.family.scanout=[](void *b){ return static_cast<mtl::GuCBoot *>(b)->scanout(); };
    out.family.stage=[](void *b,uint64_t root,uint64_t token){
        return static_cast<mtl::GuCBoot *>(b)->stage(root,token);
    };
    out.ranges[0]=g.ranges[0];
    out.ranges[1]=g.ranges[1];
    out.stamps=static_cast<IOBufferMemoryDescriptor *>(p->boot.stamps().ref);
    out.events={p,[](void *ctx)->uint64_t {
        auto b=static_cast<Provider *>(ctx)->boot.stamps();
        return __atomic_load_n(static_cast<uint32_t *>(b.cpu)+16,__ATOMIC_ACQUIRE);
    },[](void *ctx,uint64_t token) {
        auto &r=static_cast<Provider *>(ctx)->grant;
        r.wake(r.family.ctx,token);
    },nullptr};
    out.pin=[](void *ctx,Block b,uint32_t a){ return static_cast<Provider *>(ctx)->boot.pin(b,a); };
    out.unpin=[](void *ctx,Block b,uint32_t a){ static_cast<Provider *>(ctx)->boot.unpin(b,a); };
    out.release=[](void *ctx){
        auto provider=static_cast<Provider *>(ctx);
        if (!provider->boot.quarantined()) delete provider;
    };
    return true;
}
#pragma clang diagnostic pop
}
#endif
