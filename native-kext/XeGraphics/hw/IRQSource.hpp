// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
struct IRQSource {
    IOInterruptEventSource *irq = nullptr;
    uint8_t mode=0;
    IOWorkLoop *loop = nullptr;
    bool listen(IOService *provider, IOService *sender, IOInterruptEventSource::Action action) {
        if (irq || !provider || !sender || !action) return false;
        int index = -1;
        mode=0;
        for (int i = 0, type = 0; i < 2048 && provider->getInterruptType(i, &type) == kIOReturnSuccess; ++i) {
            if (type & kIOInterruptTypePCIMessagedX) { index = i; mode=2; break; }
            if (index < 0 && (type & kIOInterruptTypePCIMessaged)) index = i;
        }
        if (index < 0) return false;
        irq = IOInterruptEventSource::interruptEventSource(sender, action, provider, index);
        if (!irq) return false;
        loop = IOWorkLoop::workLoop();
        if (!loop || loop->addEventSource(irq) != kIOReturnSuccess) {
            if (loop) loop->release();
            loop = nullptr;
            irq->release();
            irq = nullptr;
            return false;
        }
        if (!mode) mode=1;
        irq->enable();
        return true;
    }
    void disconnect() {
        if (irq) {
            irq->disable();
            if (loop) loop->removeEventSource(irq);
            irq->release();
            irq = nullptr;
        }
        if (loop) {
            loop->release();
            loop = nullptr;
        }
    }
};
}
