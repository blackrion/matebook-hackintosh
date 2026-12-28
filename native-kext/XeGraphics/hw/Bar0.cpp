// SPDX-License-Identifier: MIT
#include "Hardware.hpp"
#include "Cold.hpp"
#ifdef KERNEL
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOLib.h>
#endif

namespace xe {
#ifdef KERNEL
// IntelXe.cpp: map BAR0 uncached. Borrowed callbacks expire with Bar0.
Bar0::~Bar0() { detach(); }
void Bar0::detach() { if (map) map->release(); map = nullptr; }
// xe_probe.cpp stage 1 uses the BAR0 mirror of the full 8 MiB GSM.
volatile uint64_t *Bar0::gsm() const {
    if (!map || map->getLength() < 0x1000000) return nullptr;
    return reinterpret_cast<volatile uint64_t *>(map->getVirtualAddress()+0x800000);
}
// Tahoe marks the PCI provider deprecated. A kernel IOKit driver cannot use PCIDriverKit.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
bool Bar0::matches(IOService *provider) {
    auto pci = OSDynamicCast(IOPCIDevice, provider);
    return pci && pci->configRead32(kIOPCIConfigVendorID) == 0x7d558086;
}
bool Bar0::attach(IOService *provider, XeMMIO &io) {
    auto pci = OSDynamicCast(IOPCIDevice, provider);
#pragma clang diagnostic pop
    if (map || !matches(provider)) return false;
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
    if (!map || !validBAR(map->getPhysicalAddress(),map->getVirtualAddress(),map->getLength(),false)) { detach(); return false; }
    io = {reinterpret_cast<void *>(map->getVirtualAddress()),
          [](void *p, uint32_t r) -> uint32_t {
              if ((r & 3) || r >= 0x390000) return ~0u;
              return static_cast<volatile uint32_t *>(p)[r/4];
          },
          [](void *p, uint32_t r, uint32_t v) {
              if (!(r & 3) && r < 0x390000) static_cast<volatile uint32_t *>(p)[r/4] = v;
          }, [](unsigned us) { IODelay(us); }};
    return true;
}
#endif

}
