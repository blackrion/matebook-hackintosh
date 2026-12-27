// SPDX-License-Identifier: MIT
#include "core/Stamp.hpp"
#include <IOKit/IORangeAllocator.h>
class vendevtCommandRec;
class vendevtBarrierRec;

class XeEventMachine final : public IOAccelEventMachineFast2 {
    OSDeclareDefaultStructors(XeEventMachine)
    xe::Stamp sequence;
public:
    IOBufferMemoryDescriptor *page = nullptr;
    using IOAccelEventMachineFast2::init;
    bool init(IOGraphicsAccelerator2 *, unsigned, int);
    unsigned getStampOffset(int);
    void writeStamp(int, vendevtCommandRec *, unsigned);
    void prepareBarrier(vendevtBarrierRec *);
    void writeBarrierElement(vendevtBarrierRec *, int, unsigned);
    bool completeBarrier(vendevtBarrierRec *);
    bool ready() const { return sequence.ready(); }
    void retire() {
        if (!ready()) return;
        auto word = static_cast<unsigned *>(page->getBytesNoCopy());
        auto value = __atomic_load_n(word, __ATOMIC_ACQUIRE);
        if (sequence.advance(value)) signalStamp(0, value);
    }
    void free() override {
        sequence.stop();
        if (page) page->release();
        IOAccelEventMachineFast2::free();
    }
};
OSDefineMetaClassAndStructors(XeEventMachine, IOAccelEventMachineFast2)
bool XeEventMachine::init(IOGraphicsAccelerator2 *g, unsigned timeout, int count) {
    if (!g || !page || count != 1 || !IOAccelEventMachineFast2::init(g, timeout, count)) return false;
    auto word = static_cast<unsigned *>(page->getBytesNoCopy());
    setStampBaseAddress(word);
    sequence.start(__atomic_load_n(word, __ATOMIC_ACQUIRE));
    return true;
}
unsigned XeEventMachine::getStampOffset(int i) { return unsigned(i) << 6; }
void XeEventMachine::writeStamp(int i, vendevtCommandRec *out, unsigned value) {
    if (!out || i) return;
    const unsigned command[] = {getStampOffset(i), value};
    __builtin_memcpy(out, command, sizeof(command));
}
// No inter-engine barrier encoder. Never report a barrier as emitted.
void XeEventMachine::prepareBarrier(vendevtBarrierRec *) {}
void XeEventMachine::writeBarrierElement(vendevtBarrierRec *, int, unsigned) {}
bool XeEventMachine::completeBarrier(vendevtBarrierRec *) { return false; }

class XeTask final : public IOAccelTask {
    OSDeclareDefaultStructors(XeTask)
public:
    static XeTask *create(IOGraphicsAccelerator2 *g, IORangeAllocator **ranges) {
        if (!g || !ranges[0] || !ranges[1]) return nullptr;
        auto task = new XeTask;
        if (task && !task->init(g, 2, ranges)) { task->release(); return nullptr; }
        return task;
    }
};
OSDefineMetaClassAndStructors(XeTask, IOAccelTask)
