// SPDX-License-Identifier: MIT
#pragma once
#include "Device.hpp"
#include "../core/KernelScanout.hpp"
#include "Diag.hpp"
#include "Routes.hpp"
#include <IOKit/IOTimerEventSource.h>
#include "DisplayLink.hpp"
#include "../../XeFramebuffer/hw/GOP.hpp"
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IORangeAllocator.h>

namespace xe {
// Kernel-only handoff. On success the platform owns reset, locked WOPCM,
// ADS, pinned LRC and stamp storage until release. On error it unwinds
// internally. No registry data is interpreted as pointers.
struct Platform {
    GraphicsDiag *diag=nullptr;
    // Keep runtime counters in the lease to leave XeGraphics at 0x1070.
    Recovery::Stats compositor{};
    uint64_t timeouts=0;
    unsigned irqActions=0, primaryEdges=0;
    Routes routes;
    SleepPCI pm{};
    bool restoring=false, changingPower=false;
    bool (*transition)(void *,SleepPCI &,PCIState &,bool)=nullptr;
    IOTimerEventSource *timer=nullptr;
    unsigned opening[2]{};
    PowerLease power{};
    DisplayLink display{};
    KernelScanout scanout;
    bool (*commitScanout)(void *,KernelScanout &,AddressSpace &,IOAccelMemoryMap *,uint64_t)=nullptr;
    bool connect(IOService *pci, IOService *accelerator, const XeMMIO &displayIO) {
        auto view = DisplayRead::from(displayIO);
        OSIterator *clients = pci->getClientIterator();
        if (!clients) return false;
        while (auto obj = clients->getNextObject()) {
            auto fb = OSDynamicCast(IOFramebuffer, obj);
            if (!fb || !fb->metaCast("XeFramebuffer") || fb->isInactive()) continue;
            IOService *service = fb;
            if (service->callPlatformFunction("XeConnectDisplayV3", false, accelerator, &family,
                                              &display, &view) == kIOReturnSuccess &&
                display.fb == fb && display.interrupt && display.produced && display.status) {
                fb->retain();
                clients->release();
                return true;
            }
            display = {};
        }
        clients->release();
        return false;
    }
    Boot image{};
    Family family{};
    Events events{};
    decltype(KernelMemory::pin) pin = nullptr;
    decltype(KernelMemory::unpin) unpin = nullptr;
    IORangeAllocator *ranges[2]{};
    IOBufferMemoryDescriptor *stamps = nullptr;
    void (*release)(void *) = nullptr;
    bool valid() const {
        return release && ranges[0] && ranges[1] && stamps && stamps->getLength() >= 4096 &&
            stamps->getBytesNoCopy() && !(uintptr_t(stamps->getBytesNoCopy()) & 3) &&
            commitScanout && family.framebuffer && family.destroy && family.decode && family.submit &&
            family.cancel && family.mode;
    }
};
}
#if XE_ALLOW_LIVE_HW_START
namespace xe { bool XeAcquireMTL7D55V1(IOService *, IOService *, Platform &); }
#endif
