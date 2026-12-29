// SPDX-License-Identifier: MIT
#pragma once
#include "../hw/GuCPhysCT.hpp"
#include "Batch.hpp"
namespace xe {
// All operations run on the device gate. Hardware owns each published tail
// until stamp retirement or DISABLE_DONE followed by DEREGISTER_DONE.
class Contexts {
public:
    static constexpr unsigned capacity=32, first=4, stride=18*4096;
    enum Kind { Display, Render, Compute, Copy };
    enum State { Free, Parked, Ready, Running, Quarantined, Banned };
    // At most six 32-byte packets per Family2 job, including first use.
    // Reserve ample headroom for wrap and hardware ring prefetch.
    static constexpr unsigned depth=32;
    struct Job { uint32_t token, event; uint64_t deadline; bool timestamp; };
    struct Slot {
        Job fifo[depth]{};
        unsigned head=0,count=0;
        Job &front() { return fifo[head]; }
        const Job &front() const { return fifo[head]; }
        uint64_t owner=0, root=0, bells=0, submissions=0, resets=0;
        uint32_t tail=0, last=0;
        const void *access[XeMaxResources]{};
        unsigned waitingOn=capacity;
        uint32_t family=0;
        bool primaryWrite=false, faulted=false, timestamp=false, prologue=true;
        const void *surface=nullptr; // borrowed from the pinned Family2 resource
        Kind kind=Render;
        State state=Free;
    };
    static unsigned irqMask(Kind kind) {
        return 1u<<(kind==Compute ? 5:kind==Copy ? 3:0);
    }
    Slot slots[capacity]{};
    unsigned refused=0, restored=0;
    struct FaultInfo {
        uint32_t action=0, extra=0, reg=0, ipehr=0;
        uint64_t va=0;
    } lastFault{};
    static constexpr unsigned stamp(unsigned i) { return 512+64*i; }
    void bind(XeMMIO,void *,uint32_t,void *,uint32_t);
    bool resume(GuCPhysCT &);
    void park();
    bool busy() const;
    bool fault(const uint32_t *,unsigned);
    bool late(const uint32_t *,unsigned) const;
    int open(uint64_t,Kind,uint64_t);
    bool submit(unsigned,uint64_t,uint64_t,const Batch * = nullptr,uint32_t event=0);
    bool available(unsigned i) const {
        for (auto &s:slots) if (s.waitingOn==i) return false;
        return true;
    }
    bool retire(unsigned,uint64_t,uint64_t);
    bool revoke(unsigned,uint64_t,bool fault);
private:
    XeMMIO io{};
    GuCPhysCT *ct=nullptr;
    uint8_t *arena=nullptr, *tokens=nullptr;
    uint32_t base=0, pageVA=0;
    uint16_t sequence=0;
    // The device exposes one Family2 channel. GPU writes are lane-local.
    // Only a contiguous prefix of completed jobs may advance that channel.
    struct Event { uint32_t stamp=0; bool done=false; };
    static constexpr unsigned window=capacity*depth;
    Event events[window]{};
    unsigned firstEvent=0,eventCount=0;
    void finish(uint32_t event,bool cancel);
    bool start(unsigned);
    bool send(unsigned,const uint32_t *,unsigned);
    bool ack(unsigned,unsigned);
    uint32_t *word(unsigned i) { return reinterpret_cast<uint32_t *>(tokens+stamp(i)); }
};
}
