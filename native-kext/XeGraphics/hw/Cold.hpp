// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
// IOPropertyMatch defers accelerator matching without sleeping in the PCI
// matching thread. The ready flag is private to the framebuffer's lock.
struct DisplayMatch {
    static constexpr auto key="XeFramebufferReady";
    template<class Nub> static bool publish(Nub *nub,unsigned async) {
        if (!nub->setProperty(key,true)) return false;
        nub->registerService(async);
        return true;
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
            if (pmcsr&3) return false;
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
inline bool validRange(uint64_t pa,uint64_t length,bool aperture) {
    return pa && !(length&(length-1)) &&
        (aperture ? length>=(32ull<<20) : length==(16ull<<20)) &&
        !(pa&(length-1)) && length<=UINT64_MAX-pa;
}
inline bool validBAR(uint64_t pa,uint64_t va,uint64_t length,bool aperture) {
    return validRange(pa,length,aperture) && va && !(va&4095) && length<=UINT64_MAX-va;
}
}
