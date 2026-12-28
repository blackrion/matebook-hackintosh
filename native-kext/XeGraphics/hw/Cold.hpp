// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
inline bool matchesPCI(uint32_t primary) { return primary==0x7d558086; }

// IOPropertyMatch defers accelerator matching without sleeping in the PCI
// matching thread. The ready flag is private to the framebuffer's lock.
struct DisplayMatch {
    static constexpr auto key="XeFramebufferReady";
    template<class Nub> static bool publish(Nub *nub,unsigned async) {
        if (!nub->setProperty(key,true)) return false;
        nub->registerService(async);
        return true;
    }
    // addMatchingNotification delivers existing matches synchronously.
    // Removal must drain callbacks before the nub loses the ready property.
    template<class Nub,class Root>
    static bool surface(Nub *nub,Root *root,unsigned async) {
        return root && !root->isInactive() && publish(nub,async);
    }
    template<class Nub,class Notifier>
    static void stop(Nub *nub,Notifier *&notification) {
        if (notification) notification->remove();
        notification=nullptr;
        withdraw(nub);
    }
    template<class Nub> static void withdraw(Nub *nub) { nub->removeProperty(key); }
};
struct PCIState {
    uint16_t before=0xffff, pmcsr=0xffff, command=0xffff;
    template<class PCI, class Sleep>
    bool prepare(PCI *pci, uint16_t &changed, Sleep sleepMS) {
        uint8_t cap=0;
        if (!pci || !pci->findPCICapability(1,&cap) || cap<0x40 || cap>0xf8 || (cap&3)) return false;
        before=pmcsr=pci->configRead16(cap+4);
        if (before==0xffff) return false;
        if (before&3) {
            // PME_Status is W1C. Never acknowledge a pending wake on a D0 request.
            pci->configWrite16(cap+4,before&0x7ffc);
            sleepMS(10);
            pmcsr=pci->configRead16(cap+4);
            if ((pmcsr&3) || ((pmcsr^before)&0x100)) return false;
        }
        command=pci->configRead16(4);
        if (command==0xffff) return false;
        if (!(command&2)) {
            changed|=2;
            pci->setMemoryEnable(true);
            command=pci->configRead16(4);
        }
        return command!=0xffff && (command&2);
    }
};
// Only the PCI owner calls this, under the same gate as IRQ retirement.
// The engine is already parked. No MMIO is allowed until D0 + DMA read back.
struct SleepPCI {
    enum Error { OK, Capability, State, Timeout, Decode, Recovery, Drain };
    unsigned sleeps=0, wakes=0, error=OK;
    bool entered=false;
    template<class PCI,class Wait>
    bool restore(PCI *pci,PCIState &state,Wait wait) {
        PCIState now;
        uint16_t changed=0;
        bool ok=now.prepare(pci,changed,wait);
        state.pmcsr=now.pmcsr;
        state.command=now.command;
        if (!ok) return false;
        if (!(now.command&4)) pci->setBusLeadEnable(true);
        state.command=pci->configRead16(4);
        return state.command!=0xffff && (state.command&6)==6;
    }
    template<class PCI,class Wait>
    bool park(PCI *pci,PCIState &state,Wait wait) {
        uint8_t cap=0;
        if (!pci || !pci->findPCICapability(1,&cap) || cap<0x40 || cap>0xf8 || (cap&3)) {
            error=Capability;
            return false;
        }
        auto old=state.pmcsr=pci->configRead16(cap+4);
        if (old&3) { error=State; return false; }
        pci->configWrite16(cap+4,(old&0x7ffc)|3);
        for (unsigned i=0;i<10;++i) {
            wait(1);
            auto v=state.pmcsr=pci->configRead16(cap+4);
            if (v!=0xffff && (v&0x103)==((old&0x100)|3)) {
                entered=true;
                ++sleeps;
                error=OK;
                return true;
            }
        }
        // Keep the engine suspended even on a verified D0 fallback.
        error=Timeout;
        if (!restore(pci,state,wait)) { error=Recovery; return false; }
        return true;
    }
    template<class PCI,class Wait>
    bool wake(PCI *pci,PCIState &state,Wait wait) {
        if (!restore(pci,state,wait)) { error=Decode; return false; }
        if (entered) { ++wakes; entered=false; }
        return true;
    }
};
inline bool validRange(uint64_t pa,uint64_t length,bool aperture) {
    return pa && !(length&(length-1)) &&
        (aperture ? length>=(32ull<<20) : length==(16ull<<20)) &&
        !(pa&(length-1)) && length<=UINT64_MAX-pa;
}
inline bool validBAR(uint64_t pa,uint64_t va,uint64_t length,bool aperture) {
    return validRange(pa,length,aperture) && va && !(va&4095) && length<=UINT64_MAX-va;
}
// The display shares BAR0 and borrows BAR2. Only PCIBinding opens the nub
// and owns bus mastering. Keep the pre-family path testable on one PCI nub.
template<class PCI,class Bar,class IO,class Wait>
bool prepareDisplay(PCI *pci,PCIState &state,uint16_t &changed,Bar &bar,IO &io,Wait wait) {
    return state.prepare(pci,changed,wait) && bar.attach(pci,io);
}
// 25G342 IOFramebuffer::start calls copyController(1) before open.
// The first power callback expects the controller to exist already.
template<class FB>
bool identifyDisplay(FB *fb,uint64_t registryID) {
    return registryID && fb->setProperty("IOFBDependentID",registryID,64) &&
           fb->setProperty("IOFBDependentIndex",0ull,32);
}
}
