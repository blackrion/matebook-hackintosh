// SPDX-License-Identifier: MIT
// KDK objects are stand-ins. Exercise the actual pipe, provider decoder,
// transaction, panel MMIO and primary VBlank code without opening a GPU.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <IOKit/IOReturn.h>
#include "Sim.hpp"
#include "../XeFramebuffer/hw/VBlank.hpp"
#include "../XeFramebuffer/hw/Modeset.hpp"
#include "../XeGraphics/core/AccelConfig.hpp"

struct OSObject {};
struct IOService:OSObject {
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
    virtual void free() {}
};
struct IOPCIDevice:IOService {};
struct IOFramebuffer:IOService {};
struct IOGraphicsAccelerator2:IOService {};
struct IOAccelResource2 {};
struct IOAccelEvent {};
class IOAccelSysMemory {};
struct IOAccelShared2 {};
struct IOMemoryDescriptor {};
struct IOAccelDisplayMachine:IOService {
    using IOService::start;
    bool start(IOPCIDevice *) { return true; }
};
#include "../XeGraphics/hw/DisplayDecode.hpp"
struct IOAccelDisplayPipeTransaction2 {
    uint8_t data[0x1b8]{},state[0x170]{};
    template<class T> void put(unsigned off,T value) { memcpy(state+off,&value,sizeof(value)); }
    void set(unsigned id,uint64_t dirty,IOAccelResource2 *resource=nullptr) {
        memset(data,0,sizeof(data));
        memset(state,0,sizeof(state));
        auto ptr=state;
        memcpy(data+0x38,&ptr,sizeof(ptr));
        memcpy(data+0x48,&dirty,sizeof(dirty));
        memcpy(data+0x54,&id,sizeof(id));
        put(0x30,resource);
        float rect[]={0,0,2880,1920};
        memcpy(state+0x48,rect,sizeof(rect));
        memcpy(state+0x58,rect,sizeof(rect));
    }
};
using Tx=IOAccelDisplayPipeTransaction2;
constexpr auto defer=IOReturn(0xe0014042);
struct IOAccelDisplayPipe:IOService {
    unsigned events=0,interrupts=0;
    bool init(IOGraphicsAccelerator2 *,IOAccelDisplayMachine *,IOFramebuffer *,unsigned) { return true; }
    IOReturn submitTransaction(Tx *t) {
        auto error=xe::DisplayArgs::field<IOReturn>(t,0x58);
        return error ? error:defer;
    }
    void signal_event_interrupt() { ++events; }
    void signalTransactionInterrupt(void *) { ++interrupts; }
};
using IORecursiveLock=std::recursive_mutex;
static auto IORecursiveLockAlloc() { return new IORecursiveLock; }
static void IORecursiveLockFree(IORecursiveLock *p) { delete p; }
namespace xe { struct Locked { std::lock_guard<IORecursiveLock> guard; explicit Locked(IORecursiveLock *p):guard(*p) {} }; }
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name,base)
#define XE_FIRST(...) do { if (false) std::printf(__VA_ARGS__); } while (0)
#include "../XeGraphics/Display.inc"

struct Pin {
    Family::Offer offer{};
    uint64_t fence=0;
    static bool pin(void *,unsigned) { return false; }
    static uint64_t page(void *,unsigned) { return 0; }
    static void drop(void *) {}
};
struct Rig {
    Sim sim;
    XeDisplayMachine machine;
    XeDisplayPipe pipe;
    IOFramebuffer fb;
    IOGraphicsAccelerator2 gpu;
    IOAccelResource2 resource,foreign;
    IOAccelSysMemory memory;
    xe::Transaction panel;
    xe::VBlank irq;
    bool enabled=false;
    IOAccelResource2 *displayResource[3]{};
    unsigned target=3;
    uint64_t staged=0,retired=0;
    Pin *pending=nullptr;
    xe::DptPool *pool=nullptr;
    static xe::DptPool *acquire(void *) { return nullptr; }
    struct Owner {
        struct Boot {
            unsigned linearScanout() { return 0x4000000; }
            unsigned scanout(unsigned i) { assert(!i); return 0x2000000; }
        } boot;
    } owner;
    OSObject *context=nullptr;
    Family::Completion done=nullptr;
    bool pipeVBL=false;
    void finish(uint64_t fence,bool display) {
        auto fn=done;
        done=nullptr;
        assert(fn);
        bool enabledVBL=pipeVBL && (fence || display);
        fn(context,fence,display,enabledVBL);
        if (enabledVBL) pipe.signalTransactionInterrupt(nullptr); // 0x4a8a7
    }
    Rig():panel(sim.io(),this,[](void *p,uint64_t token){ static_cast<Rig *>(p)->finish(token,false); },8) {
        sim.regs={{0x60000,(3249u<<16)|2879},{0x6000c,(2047u<<16)|1919},
                  {0x70008,0xc0000000},{0x60400,0x8a000006},{0x60410,0x21},
                  {0x70180,0x84000008},{0x7019c,0x100000},{0x701ac,0x100000},
                  {0x70190,(1919u<<16)|2879},{0x70188,180},{0x60010,(2047u<<16)|1919},
                  {0x60014,xe::Modeset::pulse}};
        auto &ops=pipe.ops;
        ops.ctx=this;
        ops.mode=[](void *p,bool on){ static_cast<Rig *>(p)->enabled=on; };
        ops.framebuffer=[](void *p,IOFramebuffer *,IOAccelResource2 *r){
            auto &s=*static_cast<Rig *>(p);
            s.displayResource[0]=r;
            return &s.memory;
        };
        ops.destroy=[](void *p,IOFramebuffer *,IOAccelResource2 *r){
            auto &s=*static_cast<Rig *>(p);
            assert(r==s.displayResource[0]);
            s.displayResource[0]=nullptr;
        };
        ops.cancel=[](void *p,IOFramebuffer *,OSObject *){ assert(!static_cast<Rig *>(p)->done); };
        ops.decode=[](void *p,const xe::DisplayArgs &a,xe::Flip &f,Family::Transfer &x){
            return xe::decodeDisplay<Pin>(*static_cast<Rig *>(p),a,f,x);
        };
        ops.submit=[](void *p,IOFramebuffer *,xe::Flip f,Family::Transfer &,OSObject *ctx,
                      Family::Completion fn){
            auto &s=*static_cast<Rig *>(p);
            if (s.done || !(f.display ? s.panel.submitDisplay(f.ggtt):
                s.panel.submitTransaction(f.fence,f.ggtt,f.guard,f.dpt))) return false;
            s.done=fn;
            s.context=ctx;
            return true;
        };
        machine.ops=ops;
        assert(pipe.init(&gpu,&machine,&fb,0));
        assert(machine.displayModeWillChange() && !enabled);
        assert(machine.displayModeDidChange() && enabled);
        assert(pipe.initFramebufferResource(0,&resource));
        assert(machine.displayModeWillChange());
        pipe.destroyFramebufferResource(0,&resource);
        xe::Modeset mode;
        assert(xe::GOP::probe(xe::DisplayRead::from(sim.io()),mode.boot));
        assert(mode.change(sim.io(),mode.startup(),{1,0},[] {})==xe::Modeset::Unchanged);
        assert(machine.displayModeDidChange() && pipe.initFramebufferResource(0,&resource));
        assert(xe::allowClient(4,true) && !xe::allowClient(4,false) && !xe::allowClient(2,true));
    }
    ~Rig() { pipe.free(); }
    void edge(bool latch=true) {
        auto &r=sim.regs;
        auto n=++r[0x70040];
        if (latch) r[0x701ac]=r[0x7019c];
        auto before=panel.displayRetired;
        irq.handle({n,true,false,false},panel,n*xe::PanelMode::frameNs);
        if (before!=panel.displayRetired) finish(0,true);
    }
    void run() {
        Tx t[5];
        unsigned head=0,tail=0;
        // Boot #8 case at 0x4cc8a. No armed callback, head cannot move.
        auto advance=[](IOReturn rc) { return unsigned(rc!=kIOReturnNotReady); };
        assert(4-advance(kIOReturnNotReady)==4);
        for (unsigned batch=0;batch<4;++batch) {
            pipeVBL=batch!=0;
            for (unsigned i=0;i<4;++i) {
                t[i].set(tail+1,i==0?0:i==1?0x10:1,i==3?&resource:nullptr);
                assert(pipe.submitTransaction(&t[i])==defer);
                ++tail;
            }
            assert(tail-head==4 && !done);
            for (unsigned i=0;i<4;++i) {
                auto &item=t[i];
                auto rc=pipe.performTransaction(&item);
                assert(rc==kIOReturnSuccess && done && !pipe.isTransactionComplete(&item));
                head+=advance(rc);
                pipe.signalTransactionComplete(reinterpret_cast<IOAccelEvent *>(item.data+0xa0));
                assert(!pipe.isTransactionComplete(&item));
                irq.handle({sim.regs[0x70040],false,true,true},panel,1);
                assert(!pipe.isTransactionComplete(&item));
                edge();
                assert(pipe.events==head && pipe.interrupts==head && pipe.isTransactionComplete(&item));
                assert(!pipe.isTransactionComplete(&t[4]) && !done);
                pipe.signalTransactionComplete(reinterpret_cast<IOAccelEvent *>(item.data+0xa0));
                assert(pipe.events==head);
            }
        }
        assert(head==16 && panel.displayRetired==16 && panel.linearRetired==4);
        assert(sim.regs[0x701ac]==0x4000000 && sim.regs[0x70188]==180);
        // A stale or mismatched update must not consume the GPU offer.
        t[0].set(17,1,&foreign);
        target=0;
        staged=7;
        assert(pipe.performTransaction(t)==kIOReturnUnsupported && !done);
        t[0].set(17,1,&resource);
        assert(pipe.performTransaction(t)==0 && !pipe.isTransactionComplete(t));
        assert(!panel.produced(6,17*xe::PanelMode::frameNs));
        assert(panel.produced(7,16*xe::PanelMode::frameNs+1));
        edge();
        assert(pipe.isTransactionComplete(t) && panel.stats().latched==1 && !panel.stats().missed);
        assert(sim.regs[0x701ac]==0x2000000 && sim.regs[0x70188]==90);
        retired=staged;
        assert(pipe.performTransaction(t)==kIOReturnUnsupported && !done);
        staged=0;
        t[1].set(18,1,&resource);
        assert(pipe.performTransaction(t+1)==0);
        edge(false);
        assert(!pipe.isTransactionComplete(t+1));
        edge();
        assert(pipe.isTransactionComplete(t+1) && sim.regs[0x701ac]==0x4000000);
        t[2].set(19,1,&foreign);
        assert(pipe.performTransaction(t+2)==kIOReturnUnsupported);
        t[2].put(0x20,&foreign);
        assert(pipe.performTransaction(t+2)==kIOReturnUnsupported);
        t[2].set(20,1,&resource);
        t[2].put(0x50,0xffffffffu);
        assert(pipe.performTransaction(t+2)==kIOReturnBadArgument);
        t[2].set(21,1,&resource);
        t[2].put(0x38,&foreign);
        assert(pipe.performTransaction(t+2)==kIOReturnBadArgument);
        IOReturn err=kIOReturnBadArgument;
        memcpy(t[2].data+0x58,&err,sizeof(err));
        assert(pipe.submitTransaction(t+2)==err && !done);
        t[3].set(22,0);
        assert(!pipe.performTransaction(t+3));
        assert(!panel.drain([](unsigned,unsigned){return false;}) && done);
        assert(panel.drain([](unsigned,unsigned){return true;}));
        assert(panel.cancelled==1 && pipe.isTransactionComplete(t+3) && !done);
        irq.rebase();
        t[4].set(23,0);
        assert(!pipe.performTransaction(t+4));
        edge();
        assert(pipe.isTransactionComplete(t+4) && panel.displayRetired==18);
        puts("Boot #8 replay: 4x4 deferred heads, VBL/linear/fenced Tile4, rejection, drain and resume passed");
    }
};
int main() { Rig rig; rig.run(); }
