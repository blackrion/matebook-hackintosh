// SPDX-License-Identifier: MIT
#pragma once
#ifdef KERNEL
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
// Shared with the fault-injection fixture. Keep the descriptor and mapping
// together until both the GPU and the display have relinquished the pages.
namespace xe {
struct DMAStorage {
    IOBufferMemoryDescriptor *buffer = nullptr;
    IODMACommand *command = nullptr;
    bool bound = false;
    ~DMAStorage() {
        if (bound) command->clearMemoryDescriptor();
        if (command) command->release();
        if (buffer) buffer->release();
    }
    static Block allocate(unsigned bytes) {
        if (!bytes || (bytes & 4095)) return {};
        auto s = new DMAStorage;
        if (!s) return {};
        s->buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryHostPhysicallyContiguous,
            bytes, 0x3ffffffff000ULL);
        if (!s->buffer) { delete s; return {}; }
        auto cpu = s->buffer->getBytesNoCopy();
        s->command = IODMACommand::withSpecification(kIODMACommandOutputHost64, 46, bytes,
                                                    IODMACommand::kMapped, bytes, 4096);
        if (!cpu || (uintptr_t(cpu)&4095) || !s->command ||
            s->command->setMemoryDescriptor(s->buffer) != kIOReturnSuccess) {
            delete s;
            return {};
        }
        s->bound = true;
        UInt64 off = 0;
        UInt32 count = 1;
        IODMACommand::Segment64 seg{};
        if (s->command->gen64IOVMSegments(&off, &seg, &count) != kIOReturnSuccess ||
            count != 1 || off != bytes || seg.fLength != bytes || !seg.fIOVMAddr ||
            (seg.fIOVMAddr & 4095) || seg.fIOVMAddr > (1ull<<46)-bytes) {
            delete s;
            return {};
        }
        return {s, cpu, seg.fIOVMAddr, bytes};
    }
};

struct PCIBinding {
    IOPCIDevice *pci = nullptr;
    IOService *client = nullptr;
    IOMemoryMap *bar2 = nullptr;
    Bar0 bar;
    XeMMIO io{};
    uint16_t changed = 0;
    PCIBinding() = default;
    PCIBinding(const PCIBinding &) = delete;
    ~PCIBinding() { close(); }
    void close() {
        if (!pci) return;
        if (changed & 4) pci->setBusLeadEnable(false);
        if (bar2) bar2->release();
        bar2 = nullptr;
        bar.detach();
        io = {};
        if (changed & 2) pci->setMemoryEnable(false);
        changed = 0;
        pci->close(client);
        pci = nullptr;
    }
    bool probe(IOPCIDevice *dev, IOService *sender) {
        if (pci || !sender || !dev || !Bar0::matches(dev) || !dev->open(sender)) return false;
        pci = dev;
        client = sender;
        auto cmd = pci->configRead16(kIOPCIConfigCommand);
        if (cmd == 0xffff) { close(); return false; }
        if (!(cmd & 2)) { changed |= 2; pci->setMemoryEnable(true); }
        cmd = pci->configRead16(kIOPCIConfigCommand);
        if (cmd == 0xffff || !(cmd & 2) || !bar.attach(pci, io) || !bar.gsm()) {
            close();
            return false;
        }
        bar2 = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2, kIOMapInhibitCache);
        if (!bar2 || !bar2->getVirtualAddress() || bar2->getLength() < (8u<<20)) {
            close();
            return false;
        }
        return true;
    }
    // Never enable DMA on a firmware-owned device during the read-only probe.
    bool enableDMA() {
        if (!pci) return false;
        auto cmd = pci->configRead16(kIOPCIConfigCommand);
        if (cmd == 0xffff || !(cmd & 2)) return false;
        if (!(cmd & 4)) { changed |= 4; pci->setBusLeadEnable(true); }
        cmd = pci->configRead16(kIOPCIConfigCommand);
        return cmd != 0xffff && (cmd & 6) == 6;
    }
};
}
#ifdef KERNEL
#pragma clang diagnostic pop
#endif
