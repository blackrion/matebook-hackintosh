// SPDX-License-Identifier: MIT
#if defined(KERNEL) && XE_ALLOW_LIVE_HW_START
#include "Private.hpp"
#include "Platform.hpp"
#include "Reserve.hpp"
#include "Binding.hpp"
namespace xe {
struct Provider {
    Reservation grant{};
    KernelMemory memory{};
    mtl::ReservationOwner owner;
    PCIBinding binding;
    ~Provider() {
        owner.release();
        if (grant.drop) grant.drop(grant.family.ctx);
    }
};
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
bool XeAcquireMTL7D55V1(IOService *service, IOService *client, Platform &out) {
    auto pci=OSDynamicCast(IOPCIDevice,service);
    if (!pci || !Bar0::matches(service) || out.release) return false;
    auto p=new Provider;
    if (!p) return false;
    auto &g=p->grant;
    auto &hw=p->binding;
    GOP snapshot{};
    if (!hw.probe(pci,client) || !GOP::probe(DisplayRead::from(hw.io),snapshot)) {
        delete p;
        return false;
    }
    // Validate a real DMA mapping without publishing a single GGTT entry.
    auto test=DMAStorage::allocate(4096);
    if (!test.ref) { delete p; return false; }
    delete static_cast<DMAStorage *>(test.ref);
    // Both views must agree before requesting any destructive ownership.
    if (!out.connect(pci,client,hw.io)) { delete p; return false; }
    // Firmware, GGTT ownership and Family2 callbacks are a separate contract.
    if (pci->callPlatformFunction("XeBootLeaseMTL7D55V1",false,&g,nullptr,nullptr,nullptr)
        != kIOReturnSuccess) { p->grant={}; delete p; return false; }
    if (pci->callPlatformFunction("XePowerLeaseMTL7D55V1",false,&out.power,nullptr,nullptr,nullptr)
        != kIOReturnSuccess) { delete p; return false; }

    p->memory.provider=pci;

    if (!g.drop || !g.wake || !g.ranges[0] || !g.ranges[1] || !g.pixels.ref ||
        !g.family.resolve || !g.family.framebuffer || !g.family.destroy || !g.family.decode ||
        !g.family.signal || !g.family.mode || g.bytes!=320320) { delete p; return false; }
    if (!hw.enableDMA()) { delete p; return false; }
    auto command=pci->configRead16(kIOPCIConfigCommand);
    mtl::Apertures bars{&hw,[](void *ctx,XeMMIO &io,volatile uint64_t *&gsm) {
        auto &b=*static_cast<PCIBinding *>(ctx);
        io=b.io;
        gsm=b.bar.gsm();
        return gsm!=nullptr;
    },[](void *ctx)->uint64_t {
        return static_cast<PCIBinding *>(ctx)->bar2->getLength();
    },[](void *) { /* PCIBinding outlives ReservationOwner. */ }};
    if (!p->owner.XeReserveMTL7D55V1(bars,p->memory.allocator(),pci->configRead32(kIOPCIConfigVendorID),
            command,g.base,g.length,g.pixels,g.css,g.bytes) ||
        !p->owner.XeAcquireMTL7D55V1(pci->configRead8(8),out.image)) { delete p; return false; }
    g.family.submit=out.family.submit;
    g.family.cancel=out.family.cancel;
    out.family=g.family;
    out.family.hardware=&p->owner.boot;
    out.family.scanout=[](void *b){ return static_cast<mtl::GuCBoot *>(b)->scanout(); };
    out.family.stage=[](void *b,uint64_t root,uint64_t token){
        return static_cast<mtl::GuCBoot *>(b)->stage(root,token);
    };
    out.ranges[0]=g.ranges[0];
    out.ranges[1]=g.ranges[1];
    out.stamps=static_cast<DMAStorage *>(p->owner.boot.stamps().ref)->buffer;
    out.events={p,[](void *ctx)->uint64_t {
        auto b=static_cast<Provider *>(ctx)->owner.boot.stamps();
        return __atomic_load_n(static_cast<uint32_t *>(b.cpu)+16,__ATOMIC_ACQUIRE);
    },[](void *ctx,uint64_t token) {
        auto &r=static_cast<Provider *>(ctx)->grant;
        r.wake(r.family.ctx,token);
    },nullptr};
    out.pin=[](void *ctx,Block b,uint32_t a){ return static_cast<Provider *>(ctx)->owner.boot.pin(b,a); };
    out.unpin=[](void *ctx,Block b,uint32_t a){ static_cast<Provider *>(ctx)->owner.boot.unpin(b,a); };
    out.release=[](void *ctx){
        auto provider=static_cast<Provider *>(ctx);
        if (!provider->owner.boot.quarantined()) delete provider;
    };
    return true;
}
#pragma clang diagnostic pop
}
#endif
