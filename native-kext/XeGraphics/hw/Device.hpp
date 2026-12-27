// SPDX-License-Identifier: MIT
#pragma once
#include "Owner.hpp"
#include "Interrupt.hpp"
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIFamilyDefinitions.h>

namespace xe {
// Workloop actions run in thread context. Family2 resource preparation,
// cancellation and stamp retirement must share the same mapping lifetime.
class Locked {
    IORecursiveLock *lock;
public:
    explicit Locked(IORecursiveLock *l) : lock(l) { if (lock) IORecursiveLockLock(lock); }
    ~Locked() { if (lock) IORecursiveLockUnlock(lock); }
    Locked(const Locked &) = delete;
};
struct Device {
    IORecursiveLock *gate = nullptr;
    KernelMemory memory{};
    XeHardwareOwner owner;
    Events events{};
    IOInterruptEventSource *irq = nullptr;
    IOWorkLoop *loop = nullptr;
    bool listen(IOService *sender, IOInterruptEventSource::Action action) {
        if (irq) return false;
        int type = 0;
        for (int i = 0; memory.provider->getInterruptType(i, &type) == kIOReturnSuccess; ++i) {
            if (!(type & (kIOInterruptTypePCIMessaged | kIOInterruptTypePCIMessagedX))) continue;
            irq = IOInterruptEventSource::interruptEventSource(sender, action, memory.provider, i);
            if (!irq) return false;
            loop = IOWorkLoop::workLoop();
            if (!loop || loop->addEventSource(irq) != kIOReturnSuccess) {
                if (loop) loop->release();
                loop = nullptr;
                irq->release();
                irq = nullptr;
                return false;
            }
            irq->enable();
            return true;
        }
        return false;
    }
    ~Device() { disconnect(); if (gate) IORecursiveLockFree(gate); }
    void disconnect() {
        if (!irq) return;
        irq->disable();
        loop->removeEventSource(irq);
        irq->release();
        irq = nullptr;
        loop->release();
        loop = nullptr;
    }
};
}
