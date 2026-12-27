// SPDX-License-Identifier: MIT
#pragma once
#include "Device.hpp"
#include "DisplayLink.hpp"
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IORangeAllocator.h>

namespace xe {
// Kernel-only handoff. On success the platform owns reset, locked WOPCM,
// ADS, pinned LRC and stamp storage until release. On error it unwinds
// internally. No registry data is interpreted as pointers.
struct Platform {
    DisplayLink display{};
    bool connect(IOService *pci, IOService *accelerator) {
        OSIterator *clients = pci->getClientIterator();
        if (!clients) return false;
        while (auto obj = clients->getNextObject()) {
            auto fb = OSDynamicCast(IOFramebuffer, obj);
            if (!fb || !fb->metaCast("XeFramebuffer") || fb->isInactive()) continue;
            IOService *service = fb;
            if (service->callPlatformFunction("XeConnectDisplayV1", false, accelerator, &family,
                                              &display, nullptr) == kIOReturnSuccess &&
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
