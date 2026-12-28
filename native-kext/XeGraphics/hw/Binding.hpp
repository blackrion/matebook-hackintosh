// SPDX-License-Identifier: MIT
#pragma once
#include "Cold.hpp"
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
    uint64_t *pages=nullptr;
    static uint64_t page(Block b,unsigned i) {
        auto s=static_cast<DMAStorage *>(b.ref);
        if (!s || i>=b.length/4096) return 0;
        return s->pages ? s->pages[i] : b.pa+uint64_t(i)*4096;
    }
    ~DMAStorage() {
        delete[] pages;
        if (bound) command->clearMemoryDescriptor();
        if (command) command->release();
        if (buffer) buffer->release();
    }
    static Block allocate(unsigned bytes,CacheMode cache=CacheMode::Default,bool scattered=false) {
        if (!bytes || (bytes & 4095)) return {};
        auto s = new DMAStorage;
        if (!s) return {};
        // GGTT/DPT supply contiguity. Only linear consumers (notably
        // AddressSpace's table pool) need a single IOVM segment.
        unsigned flags=kIODirectionInOut;
        if (cache==CacheMode::Inhibit) flags|=kIOMapInhibitCache;
        if (cache==CacheMode::WriteCombine) flags|=kIOMapWriteCombineCache;
        if (!scattered) flags|=kIOMemoryPhysicallyContiguous;
        s->buffer=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,flags,bytes,0x3ffffffff000ULL);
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
        if (scattered) {
            s->pages=new uint64_t[bytes/4096];
            if (!s->pages) { delete s; return {}; }
        }
        // One forward walk per mapping. Cache immutable page addresses
        // until clearMemoryDescriptor, including across reset and rollback.
        constexpr UInt32 batch=16;
        UInt64 off=0, first=0;
        do {
            UInt64 pos=off;
            UInt32 count=scattered ? batch : 1;
            IODMACommand::Segment64 segments[batch]{};
            if (s->command->gen64IOVMSegments(&off,segments,&count)!=kIOReturnSuccess ||
                !count || count>batch || off<=pos || off>bytes ||
                (!scattered && (count!=1 || off!=bytes))) {
                delete s;
                return {};
            }
            for (UInt32 i=0;i<count;++i) {
                const auto &seg=segments[i];
                if (!seg.fLength || seg.fLength>off-pos || !seg.fIOVMAddr ||
                    ((seg.fIOVMAddr|seg.fLength)&4095) || seg.fIOVMAddr>(1ull<<46)-seg.fLength) {
                    delete s;
                    return {};
                }
                if (!pos) first=seg.fIOVMAddr;
                if (scattered) for (UInt64 delta=0;delta<seg.fLength;delta+=4096)
                    s->pages[(pos+delta)/4096]=seg.fIOVMAddr+delta;
                pos+=seg.fLength;
            }
            if (pos!=off) { delete s; return {}; }
        } while (off<bytes);
        return {s,cpu,first,bytes};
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
    bool probe(IOPCIDevice *dev, IOService *sender, PCIState &state) {
        if (pci || !sender || !dev || !Bar0::matches(dev) || !dev->open(sender)) return false;
        pci = dev;
        client = sender;
        if (!state.prepare(pci,changed,[](unsigned ms){ IOSleep(ms); }) ||
            !bar.attach(pci, io) || !bar.gsm()) {
            close();
            return false;
        }
        bar2 = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2, kIOMapInhibitCache);
        if (!bar2 || !validBAR(bar2->getPhysicalAddress(),bar2->getVirtualAddress(),bar2->getLength(),true)) {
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
