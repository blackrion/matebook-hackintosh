// SPDX-License-Identifier: MIT
#pragma once
#include "Device.hpp"
#include "DisplayLink.hpp"
#include "../../XeFramebuffer/hw/GOP.hpp"
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IORangeAllocator.h>

namespace xe {
// Kernel-only handoff. On success the platform owns reset, locked WOPCM,
// ADS, pinned LRC and stamp storage until release. On error it unwinds
// internally. No registry data is interpreted as pointers.
// Trusted boot integration supplies signed CSS, exclusive DMA-visible ranges
// and the Family2 resource owner. No registry or userspace pointer decoding.
struct Reservation {
    const uint8_t *css;
    unsigned bytes, base, length;
    Block pixels;
    Family family;
    IORangeAllocator *ranges[2];
    void (*wake)(void *,uint64_t);
    void (*drop)(void *);
};
struct Platform {
    PowerLease power{};
    DisplayLink display{};
    bool connect(IOService *pci, IOService *accelerator, const XeMMIO &displayIO) {
        auto view = DisplayRead::from(displayIO);
        OSIterator *clients = pci->getClientIterator();
        if (!clients) return false;
        while (auto obj = clients->getNextObject()) {
            auto fb = OSDynamicCast(IOFramebuffer, obj);
            if (!fb || !fb->metaCast("XeFramebuffer") || fb->isInactive()) continue;
            IOService *service = fb;
            if (service->callPlatformFunction("XeConnectDisplayV2", false, accelerator, &family,
                                              &display, &view) == kIOReturnSuccess &&
                display.fb == fb && display.interrupt && display.produced) {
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
            family.framebuffer && family.destroy && family.decode && family.submit &&
            family.cancel && family.signal;
    }
};
}
#if XE_ALLOW_LIVE_HW_START
namespace xe { bool XeAcquireMTL7D55V1(IOService *, IOService *, Platform &); }
#endif
