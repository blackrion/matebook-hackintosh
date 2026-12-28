// SPDX-License-Identifier: MIT
#include "GuCBoot.hpp"
namespace xe::mtl {
// MTL media GSI relocation applies only below 0x40000. The two doorbells,
// VF scratch mailboxes and GT_PM_CONFIG are absolute uncore registers.
XeMMIO GuCBoot::mediaIO() {
    return {&io,[](void *p,uint32_t r) {
        return static_cast<XeMMIO *>(p)->read(r<0x40000?r+0x380000:r);
    },[](void *p,uint32_t r,uint32_t v) {
        static_cast<XeMMIO *>(p)->write(r<0x40000?r+0x380000:r,v);
    },io.delayUS};
}
// GT1 runs only the power GuC. IntelXe::gucReset uses GRDOM_GUC here,
// never GRDOM_FULL. Wa_14025883347 starts at media 13.01, not MTL 13.00.
static bool resetMedia(XeMMIO io) {
    io.write(0x941c,1u<<3);
    return io.poll(0x941c,1u<<3,0,5000) && io.poll(0xc000,1,1,5000);
}
bool GuCBoot::loadMedia() {
    if (!active || unsafe || mediaActive || !primary) return false;
    checkpoint(Diagnostic::Force);
    if (!powerWake.acquire(1)) return false;
    if (diag) { diag->fw[1]=true; diag->guc=3; }
    checkpoint(Diagnostic::GuC);
    auto m=mediaIO();
    mediaActive=true; // Any partial DMA attempt requires reset before unpin.
    bool ok=resetMedia(m) && parameters(m,upload,window.address(MediaADS),revision,
                        window.address(MediaADS)+uint32_t(blocks[MediaADS].length)-2*page,true) &&
        uploadGuC(m,static_cast<const uint8_t *>(blocks[CSS].cpu),uint32_t(blocks[CSS].length),window.address(CSS)) &&
        mediaCT.enable(io,static_cast<CTMemory *>(blocks[MediaCT].cpu),window.address(MediaCT),true);
    if (diag) diag->gt[1].capture(m);
    return powerWake.release(1) && ok;
}
bool GuCBoot::stopMedia() {
    if (!mediaActive) return true;
    if (!powerWake.acquire(1)) return false;
    bool ok=resetMedia(mediaIO());
    if (!powerWake.release(1) || !ok) return false;
    mediaCT.invalidate();
    mediaActive=false;
    return true;
}
bool GuCBoot::power(PowerLease &out) {
    if (!blocks[PowerPages].cpu || unsafe) return false;
    PowerIO bus{this,[](void *p,unsigned gt,bool on) {
        auto &w=static_cast<GuCBoot *>(p)->powerWake;
        return on?w.acquire(gt):w.release(gt);
    },[](void *p,unsigned gt,const uint32_t *m,unsigned n) {
        auto &b=*static_cast<GuCBoot *>(p);
        auto ct=gt?&b.mediaCT:b.primary;
        return ct && ct->command(m,n);
    },[](void *p,unsigned gt,uint32_t op) {
        auto &b=*static_cast<GuCBoot *>(p);
        auto ct=gt?&b.mediaCT:b.primary;
        return op==0x5507 && ct && ct->softReset();
    },[](void *p,uint32_t reg,uint32_t *v) {
        *v=static_cast<GuCBoot *>(p)->io.read(reg);
        return *v!=~0u;
    },[](void *,volatile uint32_t *,unsigned) { __atomic_thread_fence(__ATOMIC_SEQ_CST); },
    [](void *p,unsigned us) {
#ifdef KERNEL
        if (us==1000) { IOSleep(1); return; }
#endif
        static_cast<GuCBoot *>(p)->io.delayUS(us);
    },[](void *p,unsigned gt) {
        auto &b=*static_cast<GuCBoot *>(p);
        auto regs=gt ? b.mediaIO() : b.io;
        // POWERGATE_ENABLE. Media 13.00 must leave VDN gating off.
        const unsigned pg=gt ? 2u : 1u;
        regs.write(0xa210,pg);
        return regs.read(0xa210)==pg;
    }};
    for (unsigned gt=0;gt<2;++gt) {
        auto caps=io.read(gt?0x138020:0x138000);
        auto mhz=[](uint32_t x){return ((x&511)*50+1)/3;};
        auto min=mhz(caps>>16),max=mhz(caps);
        if (caps==~0u || !min || min>max) return false;
        const Slot slot=gt ? MediaCT : PowerPages;
        const unsigned off=gt ? sizeof(CTMemory) : 0;
        out.gt[gt]={bus,static_cast<uint32_t *>(blocks[slot].cpu)+off/4,
                    window.address(slot)+off,min,max,max};
    }
    out.restoreMedia=[](void *p){return static_cast<GuCBoot *>(p)->loadMedia();};
    out.onOrdinal=2;
    return true;
}
}
