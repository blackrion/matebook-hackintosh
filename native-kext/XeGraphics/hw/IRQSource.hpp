// SPDX-License-Identifier: MIT
#pragma once
namespace xe {
struct IRQSource {
    IOInterruptEventSource *irq = nullptr;
    IOWorkLoop *loop = nullptr;
    bool listen(IOService *provider, IOService *sender, IOInterruptEventSource::Action action) {
        if (irq || !provider || !sender || !action) return false;
        int index = -1;
        for (int i = 0, type = 0; i < 2048 && provider->getInterruptType(i, &type) == kIOReturnSuccess; ++i) {
            if (type & kIOInterruptTypePCIMessagedX) { index = i; break; }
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
        irq->enable();
        return true;
    }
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
