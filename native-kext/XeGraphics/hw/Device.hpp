// SPDX-License-Identifier: MIT
#pragma once
#include "Owner.hpp"
#include "Interrupt.hpp"
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIFamilyDefinitions.h>

#include "IRQSource.hpp"
class XeAccelSharedUserClient;
namespace xe {
// Workloop actions run in thread context. Family2 resource preparation,
// cancellation and stamp retirement must share the same mapping lifetime.
class Locked {
    IORecursiveLock *lock;
public:
    explicit Locked(IORecursiveLock *l) : lock(l) { if (lock) IORecursiveLockLock(lock); }
    void unlock() { if (lock) IORecursiveLockUnlock(lock); lock=nullptr; }
    ~Locked() { unlock(); }
    Locked(const Locked &) = delete;
};
struct Device {
    IORecursiveLock *gate = nullptr;
    KernelMemory memory{};
    XeHardwareOwner owner;
    ::XeAccelSharedUserClient *clients[Contexts::capacity]{};
    Events events{};
    IRQSource source;
    bool listen(IOService *sender, IOInterruptEventSource::Action action) {
        return source.listen(memory.provider, sender, action);
    }
    void disconnect() { source.disconnect(); }
    ~Device() { disconnect(); if (gate) IORecursiveLockFree(gate); }
};
}
