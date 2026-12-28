// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "../XeGraphics/hw/Owner.hpp"
#include "../XeFramebuffer/hw/GOP.hpp"

enum Failure { OK, WrongID, Busy, Memory, Map, Short, Aperture, Master, Buffer, Command,
               Bind, Segment, Split, Overflow, NoIRQ, Source, Loop, Add, Unstable };
static Failure fail;
static int alive, bound, calls, reads;
static bool msix;
using UInt64 = uint64_t;
using UInt32 = uint32_t;
constexpr int kernel_task=0, kIODirectionInOut=3, kIOMemoryPhysicallyContiguous=16,
    kIOMemoryHostPhysicallyContiguous=128, kIODMACommandOutputHost64=1,
    kIOPCIConfigCommand=4, kIOPCIConfigBaseAddress2=24, kIOMapInhibitCache=1,
    kIOInterruptTypePCIMessagedX=0x20000, kIOInterruptTypePCIMessaged=0x10000,
    kIOReturnSuccess=0;
struct IOBufferMemoryDescriptor {
    void *data;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int,int flags,unsigned n,uint64_t mask) {
        assert(flags==147 && mask==0x3ffffffff000ULL);
        if (fail==Buffer) return nullptr;
        ++alive;
        return new IOBufferMemoryDescriptor{aligned_alloc(4096,n)};
    }
    void *getBytesNoCopy() { return data; }
    void release() { --alive; free(data); delete this; }
};
struct IODMACommand {
    enum { kMapped };
    struct Segment64 { UInt64 fIOVMAddr, fLength; };
    static IODMACommand *withSpecification(int,int bits,unsigned n,int,unsigned limit,int align) {
        assert(bits==46 && n==limit && align==4096);
        if (fail==Command) return nullptr;
        ++alive;
        return new IODMACommand;
    }
    int setMemoryDescriptor(IOBufferMemoryDescriptor *) { if (fail==Bind) return 1; ++bound; return 0; }
    int gen64IOVMSegments(UInt64 *off,Segment64 *s,UInt32 *n) {
        assert(*n==1 && !*off);
        *off=fail==Split?2048:4096;
        *s={fail==Overflow?1ull<<46:0x400000ull,*off};
        return fail==Segment;
    }
    void clearMemoryDescriptor() { --bound; }
    void release() { --alive; delete this; }
};
struct IOService {
    int getInterruptType(int i,int *type) {
        if (fail==NoIRQ || i>(msix?2:1)) return 1;
        if (i==2) { *type=kIOInterruptTypePCIMessagedX; return 0; }
        *type=i?kIOInterruptTypePCIMessaged:0;
        return 0;
    }
};
struct IOMemoryMap {
    unsigned getVirtualAddress() { return 1; }
    unsigned getLength() { return 1<<28; }
    void release() { --alive; delete this; }
};
struct IOPCIDevice : IOService {
    bool opened=false;
    unsigned cmd=0;
    bool open(IOService *) { return opened=fail!=Busy; }
    void close(IOService *) { assert(opened); opened=false; }
    unsigned configRead16(int) { return cmd; }
    void setMemoryEnable(bool v) { if (fail!=Memory) cmd=(cmd&~2u)|(v?2:0); }
    void setBusLeadEnable(bool v) { if (fail!=Master) cmd=(cmd&~4u)|(v?4:0); }
    IOMemoryMap *mapDeviceMemoryWithRegister(int,int) {
        if (fail==Aperture) return nullptr;
        ++alive;
        return new IOMemoryMap;
    }
};
struct IOInterruptEventSource {
    using Action=void (*)();
    Action callback;
    bool enabled=false;
    static IOInterruptEventSource *interruptEventSource(IOService *,Action a,IOService *,int i) {
        assert(i==(msix?2:1));
        if (fail==Source) return nullptr;
        ++alive;
        return new IOInterruptEventSource{a};
    }
    void enable() { enabled=true; }
    void disable() { enabled=false; }
    void release() { assert(!enabled); --alive; delete this; }
};
struct IOWorkLoop {
    static IOWorkLoop *workLoop() {
        if (fail==Loop) return nullptr;
        ++alive;
        return new IOWorkLoop;
    }
    int addEventSource(IOInterruptEventSource *) { return fail==Add; }
    void removeEventSource(IOInterruptEventSource *s) { assert(!s->enabled); }
    void release() { --alive; delete this; }
};
namespace xe {
struct Bar0 {
    bool held=false;
    static bool matches(IOPCIDevice *) { return fail!=WrongID; }
    bool attach(IOPCIDevice *,XeMMIO &io) {
        if (fail==Map) return false;
        held=true;
        ++alive;
        io.load=[](void *,uint32_t r)->uint32_t {
            ++reads;
            switch (r) {
                case 0x70008: return 0xc0000000;
                case 0x60400: return 0x8a100006;
                case 0x70180: return 0x82100000;
                case 0x7019c: return fail==Unstable && reads>12?0x2000:0x1000;
                case 0x701ac: return 0x1000;
                case 0x70188: return 180;
                case 0x70190: return (1919u<<16)|2879;
                case 0x60000: return (3249u<<16)|2879;
                case 0x6000c: return (2047u<<16)|1919;
                case 0x70030: return 0x20;
                case 0x7018c: case 0x701a4: return 0;
                default: abort();
            }
        };
        io.store=[](void *,uint32_t,uint32_t){ abort(); };
        return true;
    }
    uint64_t *gsm() { static uint64_t p; return fail==Short?nullptr:&p; }
    void detach() { if (held) --alive; held=false; }
};
}
#include "../XeGraphics/hw/Binding.hpp"
#include "../XeGraphics/hw/IRQSource.hpp"
static bool start(IOPCIDevice &pci) {
    IOService client;
    xe::PCIBinding hw;
    if (!hw.probe(&pci,&client)) return false;
    xe::GOP g{};
    auto view=xe::DisplayRead::from(hw.io);
    assert(view.read(0x180000)==~0u && view.read(0x3fffc)==~0u && view.read(0x70009)==~0u);
    if (!xe::GOP::probe(view,g)) return false;
    assert(g.linear(1<<28) && !g.linear(1<<20));
    auto bad=g;
    bad.ddi^=1<<20;
    assert(!bad.native());
    bad=g;
    bad.h++;
    assert(!bad.native());
    bad=g;
    bad.stride++;
    assert(!bad.linear(1<<28));
    g.ctl|=5<<10;
    assert(!g.linear(1<<28));
    if (!hw.enableDMA()) return false;
    auto b=xe::DMAStorage::allocate(4096);
    if (!b.ref) return false;
    assert(bound==1 && b.pa==0x400000);
    xe::IRQSource irq;
    bool ok=irq.listen(&pci,&client,[]{ ++calls; });
    if (ok) {
        std::thread worker([&]{ assert(irq.irq->enabled); irq.irq->callback(); });
        worker.join();
    }
    irq.disconnect();
    irq.disconnect();
    delete static_cast<xe::DMAStorage *>(b.ref);
    return ok;
}
int main() {
    for (int i=0;i<=Unstable;++i) {
        fail=Failure(i);
        reads=0;
        IOPCIDevice pci;
        assert(start(pci)==(fail==OK));
        assert(!pci.opened && !pci.cmd && !alive && !bound);
    }
    fail=OK;
    IOPCIDevice pci;
    pci.cmd=7;
    msix=true;
    assert(start(pci) && pci.cmd==7 && !pci.opened && !alive && !bound && calls==2);
    puts("PCI/GOP/DMA/IRQ: 2 starts, 18 injected failures, all resources returned");
}
