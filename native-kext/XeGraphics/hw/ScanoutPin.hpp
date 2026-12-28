// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/IODMACommand.h>
#include "Family.hpp"

namespace xe {
// Never borrow a client's DMA command for scanout. Its completion may run
// before the display IRQ. The mailbox and the DPT each own one reference.
struct ScanoutPin {
    Family::Offer offer;
    uint64_t fence;
    IODMACommand *dma=nullptr;
    unsigned refs=1;
    ScanoutPin(const Family::Offer &o,uint64_t f):offer(o),fence(f) { offer.owner->retain(); }
    ~ScanoutPin() {
        if (dma) { dma->clearMemoryDescriptor(); dma->release(); }
        offer.owner->release();
    }
    static void drop(void *ptr) {
        auto s=static_cast<ScanoutPin *>(ptr);
        if (s && !__atomic_sub_fetch(&s->refs,1,__ATOMIC_ACQ_REL)) delete s;
    }
    static bool pin(void *ptr,unsigned bytes) {
        auto s=static_cast<ScanoutPin *>(ptr);
        if (s->dma || s->offer.memory->getLength()!=bytes) return false;
        IODMACommand *cmd=IODMACommand::withSpecification(kIODMACommandOutputHost64,46,4096,
                                                IODMACommand::kMapped,bytes,4096);
        if (!cmd) return false;
        if (cmd->setMemoryDescriptor(s->offer.memory)!=kIOReturnSuccess) {
            cmd->release();
            return false;
        }
        s->dma=cmd;
        __atomic_add_fetch(&s->refs,1,__ATOMIC_RELAXED);
        return true;
    }
    static uint64_t page(void *ptr,unsigned offset) {
        auto s=static_cast<ScanoutPin *>(ptr);
        IODMACommand::Segment64 seg{};
        UInt64 pos=offset;
        UInt32 count=1;
        if (s->dma->gen64IOVMSegments(&pos,&seg,&count)!=kIOReturnSuccess ||
            count!=1 || pos!=offset+4096 || seg.fLength!=4096) return 0;
        return seg.fIOVMAddr;
    }
};
}
