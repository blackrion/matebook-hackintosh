// SPDX-License-Identifier: MIT
#pragma once
#ifdef KERNEL
#include <IOKit/IODMACommand.h>
#endif

namespace xe {
// IODMACommand autoPrepare prepares the command, not the underlying VM
// pages. The caller owns the descriptor through bind. On success the command
// retains it until clear, so drop needs a temporary reference across clear.
struct WiredDMA {
    static IODMACommand *bind(IOMemoryDescriptor *d,unsigned bytes,unsigned segment=4096) {
        IODMACommand *cmd=IODMACommand::withSpecification(kIODMACommandOutputHost64,46,segment,
                                                IODMACommand::kMapped,bytes,4096);
        if (!cmd) return nullptr;
        if (d->prepare(kIODirectionInOut)==kIOReturnSuccess) {
            if (cmd->setMemoryDescriptor(d)==kIOReturnSuccess) return cmd;
            // Auto-prepare can fail after the command retained the descriptor.
            cmd->clearMemoryDescriptor();
            d->complete(kIODirectionInOut);
        }
        cmd->release();
        return nullptr;
    }
    static uint64_t page(IODMACommand *cmd,unsigned offset) {
        UInt64 pos=offset;
        UInt32 count=1;
        IODMACommand::Segment64 seg{};
        if (!cmd || (offset&4095) || cmd->gen64IOVMSegments(&pos,&seg,&count)!=kIOReturnSuccess ||
            count!=1 || pos!=UInt64(offset)+4096 || seg.fLength!=4096 ||
            seg.fIOVMAddr>=(1ull<<46) || (seg.fIOVMAddr&4095)) return 0;
        return seg.fIOVMAddr;
    }
    static void drop(IODMACommand *&cmd) {
        if (!cmd) return;
        // bind only accepts mutable descriptors. getMemoryDescriptor exposes
        // a const view of the same object and clear releases the command's ref.
        auto d=const_cast<IOMemoryDescriptor *>(cmd->getMemoryDescriptor());
        d->retain();
        cmd->clearMemoryDescriptor();
        d->complete(kIODirectionInOut);
        d->release();
        cmd->release();
        cmd=nullptr;
    }
    static bool snapshot(IOMemoryDescriptor *source,void *dst,unsigned bytes) {
        if (!dst || source->prepare(kIODirectionInOut)!=kIOReturnSuccess) return false;
        bool ok=source->readBytes(0,dst,bytes)==bytes;
        source->complete(kIODirectionInOut);
        return ok;
    }
};
}
