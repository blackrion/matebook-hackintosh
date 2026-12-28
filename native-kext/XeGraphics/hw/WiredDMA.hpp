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
