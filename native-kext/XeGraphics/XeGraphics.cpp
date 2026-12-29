// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "core/Discovery.hpp"
#include "core/SurfaceGrant.hpp"
#include <kern/task_ref.h>
#include "Gate.hpp"
#include "core/Breadcrumb.hpp"
#include "core/Cache.h"
#include "core/TaskRanges.hpp"
#include "core/AccelConfig.hpp"
#include "core/FamilyList.hpp"
#include "core/Sealed.hpp"
#include "core/Counters.hpp"
#include "../XeMTLDriver/Segment.h"
#include "../XeMTLDriver/Surface.h"
#include "hw/Device.hpp"
#include "hw/Family.hpp"
#include "Display.inc"
#include "hw/Platform.hpp"
#include "Events.inc"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "hw/WiredDMA.hpp"
#include <mach/kmod.h>
#include <kern/clock.h>
#include <IOKit/IOLib.h>

inline void *operator new(size_t, void *p) noexcept { return p; }

// Keep the Family2 wire ABI, task checks, asynchronous wake port and
// close/death handling in the owning superclass. Never accept a user PA.
#define XE_TRACE_METHOD(type, event, ...) do { \
    if (type==6 && selector==0) XE_FIRST("XeGFX: type=6 selector=0 " event "\n", ##__VA_ARGS__); \
    if (type==6 && selector==7) XE_FIRST("XeGFX: type=6 selector=7 " event "\n", ##__VA_ARGS__); \
    if (type==8 && selector==0) XE_FIRST("XeGFX: type=8 selector=0 " event "\n", ##__VA_ARGS__); \
    if (type==8 && selector==1) XE_FIRST("XeGFX: type=8 selector=1 " event "\n", ##__VA_ARGS__); \
} while (0)
#define XE_EXTERNAL(parent, type) \
    IOReturn externalMethod(UInt32 selector, IOExternalMethodArguments *args, \
                            IOExternalMethodDispatch *dispatch, OSObject *target, void *ref) override { \
        XE_TRACE_METHOD(type,"enter"); \
        auto invoke=[&]() -> IOReturn { \
        if (!xe::implemented(type, selector)) return kIOReturnUnsupported; \
        if (!XE_ALLOW_LIVE_HW_START || isInactive()) return kIOReturnNotReady; \
        if (!args) return kIOReturnBadArgument; \
        auto in=args->structureInputDescriptor ? args->structureInputDescriptor->getLength():args->structureInputSize; \
        auto out=args->structureOutputDescriptor ? args->structureOutputDescriptorSize:args->structureOutputSize; \
        if (in>UINT32_MAX || out>UINT32_MAX || (in && !args->structureInputDescriptor && !args->structureInput) || \
            !xe::accepts(xe::route(type,selector),args->scalarInputCount,unsigned(in),unsigned(out), \
                         args->asyncWakePort!=nullptr,args->scalarOutputCount)) return kIOReturnBadArgument; \
        if (type==8 && selector==1 && (in<sizeof(XeSubmitArgs) || (in-8)%sizeof(XeSubmitItem) || \
            (!args->structureInputDescriptor && !xeSubmitFrame(args->structureInput,in)))) return kIOReturnBadArgument; \
        if (type==5 && selector==1) XE_FIRST("XeGFX: device get_name\n"); \
        return parent::externalMethod(selector, args, dispatch, target, ref); \
        }; \
        auto result=invoke(); \
        XE_TRACE_METHOD(type,"result=0x%x",result); \
        if (type==5 && selector==1) XE_FIRST("XeGFX: get_name result=0x%x\n",result); \
        return result; \
    }

class XeAccelDevice final : public IOAccelDevice2 {
    OSDeclareDefaultStructors(XeAccelDevice)
public:
    XE_EXTERNAL(IOAccelDevice2, 5)
    bool start(IOService *p) override { return XE_ALLOW_LIVE_HW_START && IOAccelDevice2::start(p); }
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOAccelDevice2::stop(p); }
};
OSDefineMetaClassAndStructors(XeAccelDevice, IOAccelDevice2)

// 25G342 0x33b74 uses this same borrowed lookup for every segment ID.
extern "C" bool xeLookupResource(IOAccelShared2 *,unsigned,void **)
    __asm__("__ZN14IOAccelShared214lookupResourceEjPPv");
class XeAccelSharedUserClient final : public IOAccelSharedUserClient2 {
    OSDeclareDefaultStructors(XeAccelSharedUserClient)
    struct Slot {
        xe::Resource mapping;
        OSObject *surface=nullptr;
        IODMACommand *dma=nullptr;
        const IOMemoryDescriptor *backing() const { return dma ? dma->getMemoryDescriptor():nullptr; }
    };
    xe::SlotTable<Slot> slots;
    Slot *find(IOAccelResource2 *r) {
        for (auto &s:slots) if (s.mapping.matches(r)) return &s;
        return nullptr;
    }
    IOAccelShared2 *shared = nullptr;
public:
    IORecursiveLock *gate = nullptr;
    xe::AddressSpace *space = nullptr;
    xe::Graphics *gpu = nullptr;
    Family ops{};
    XeAccelSharedUserClient **slot = nullptr;
    XE_EXTERNAL(IOAccelSharedUserClient2, 6)
    bool mapped(IOAccelMemoryMap *map, uint64_t address) const {
        if (!shared) return false;
        void *r=nullptr;
        for (auto &s:slots) if ((r=s.mapping.prepared(address))) break;
        if (!r) return false;
        IOAccelMemoryMap *current = nullptr;
        __builtin_memcpy(&current, static_cast<const uint8_t *>(r)+0x40, sizeof(current));
        return current == map;
    }
    bool owns(IOAccelShared2 *key) const { return shared && shared == key; }
    bool prepare(IOAccelShared2 *, IOAccelResource2 *);
    void complete(IOAccelResource2 *r) { if (auto s=find(r)) s->mapping.complete(r); }
    uint64_t stage(Slot &,uint64_t,uint64_t);
    bool execute(const XeBatchExec &cmd,IOAccelResource2 *const *items,unsigned count) {
        auto index=xe::preparedBatch(cmd.batchResourceID,items,count,[this](unsigned id,void **out) {
            return shared && xeLookupResource(shared,id,out);
        });
        if (index<count) {
            auto object=items[index];
            auto s=find(object);
            if (!s || !s->dma || s->mapping.profileMask()) return false;
            return space->dispatchExec(*gpu,cmd,s->mapping.handle(object),s,
                [](void *p,unsigned offset,unsigned bytes,uint32_t &end) {
                    auto d=const_cast<IOMemoryDescriptor *>(static_cast<Slot *>(p)->backing());
                    if (!d || uint64_t(offset)+bytes>d->getLength()) return false;
                    auto mapping=d->createMappingInTask(kernel_task,0,kIOMapAnywhere|kIOMapReadOnly,offset,bytes);
                    if (!mapping) return false;
                    auto ptr=reinterpret_cast<const uint8_t *>(mapping->getVirtualAddress());
                    bool ok=ptr && mapping->getLength()>=bytes;
                    if (ok) {
                        __builtin_memcpy(&end,ptr+bytes-4,4);
                        xeFlushLines(ptr,bytes);
                        xeFlushFence();
                    }
                    mapping->release();
                    return ok;
                });
        }
        return false;
    }
    bool submit(IOAccelResource2 **items,unsigned count,const void *a,const void *b) {
        if (!count || count>XeMaxResources) return false;
        for (unsigned i=0;i<count;i++) {
            if (!items[i] || !find(items[i])) return false;
            for (unsigned j=0;j<i;j++) if (items[j]==items[i]) return false;
        }
        // Only the compositor primary can authorize a scanout fence.
        auto &first=*find(items[0]);
        struct StageContext { XeAccelSharedUserClient &client; Slot &first; } ctx{*this,first};
        auto stage=[](void *p,uint64_t root,uint64_t token) {
            auto &c=*static_cast<StageContext *>(p);
            return c.client.stage(c.first,root,token);
        };
        if (uintptr_t(b)<uintptr_t(a)) return false;
        auto bytes=uintptr_t(b)-uintptr_t(a);
        XeInlineBatch barrier{};
        if (bytes==sizeof(XeKernelCommand)) {
            if (!space->display) return first.mapping.submit(*gpu,items[0],a,b,&ctx,stage);
            // A legacy display timestamp must also wait for a shared writer.
            if (!xe::admission.command(a,bytes)) return false;
            barrier.opcode=XeInlineMI;
            barrier.bytes=20;
            barrier.words[0]=XeMIEnd;
            a=&barrier;
            bytes=barrier.bytes;
        }
        xe::AddressSpace::Resident list[XeMaxResources];
        for (unsigned i=0;i<count;++i) {
            auto &s=*find(items[i]);
            list[i]={s.mapping.handle(items[i]),s.backing(),s.mapping.profileMask()};
        }
        if (!space->dispatchBatch(*gpu,list,count,a,bytes,&ctx,stage)) return false;
        if (!space->display && unsigned(space->lane)<xe::Contexts::capacity)
            gpu->clients->slots[space->lane].surface=first.surface;
        return true;
    }
    void reap() { for (auto &s:slots) s.mapping.reap(); }
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || !gate || !slot || !space || !gpu ||
            !IOAccelSharedUserClient2::start(p)) return false;
        {
            xe::Locked guard(gate);
            // SharedUserClient2::new_resource 2ba42, 2bca8.
            __builtin_memcpy(&shared, reinterpret_cast<const uint8_t *>(this)+0x100, sizeof(shared));
            if (!*slot && shared && space->renew() && space->open(5) && space->open(6)) {
                space->display=false;
                *slot=this;
                return true;
            }
        }
        IOAccelSharedUserClient2::stop(p);
        return false;
    }
    void shutdown() {
        xe::Locked guard(gate);
        bool retry=slot && *slot==this && !shared;
        shared=nullptr;
        if (slot && *slot==this) {
            // A failed GuC revoke leaves the lane quarantined. Keep the
            // client and all pins reachable until teardown retries after GT
            // reset. A null shared key prevents new submissions or map walks.
            for (auto &s:slots) if (!s.mapping.close(*space,*gpu)) {
                if (!retry) retain();
                XE_FIRST("XeGFX: client DMA quarantined until reset\n");
                return;
            }
            if (!space->close(*gpu)) return;
            slots.clear();
            *slot=nullptr;
            if (space->ownerTask) {
                task_deallocate(static_cast<task_t>(space->ownerTask));
                space->ownerTask=nullptr;
            }
        }
        slot=nullptr;
        guard.unlock();
        if (retry) release();
    }
    void stop(IOService *p) override {
        shutdown();
        if (XE_ALLOW_LIVE_HW_START) IOAccelSharedUserClient2::stop(p);
    }
};
OSDefineMetaClassAndStructors(XeAccelSharedUserClient, IOAccelSharedUserClient2)

class IOAccelKernelCommand;
class XeAccelCommandQueue final : public IOAccelCommandQueue {
    OSDeclareDefaultStructors(XeAccelCommandQueue)
public:
    XE_EXTERNAL(IOAccelCommandQueue, 8)
    bool start(IOService *p) override { return XE_ALLOW_LIVE_HW_START && IOAccelCommandQueue::start(p); }
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOAccelCommandQueue::stop(p); }
    IOAccelSegmentResourceList *parseSegmentList(IOAccelShared2 *, const IOAccelSegmentResourceListHeader *,
                                                 IOAccelDeviceShmem *);
    void processSegmentKernelCommands(IOAccelSegmentResourceList *, const IOAccelKernelCommand *,
                                      const IOAccelKernelCommand *);
    void *getOwningTask() const;
    void *getGPUTask() const;
    int getOwningTaskPid() const;
    void affectedByHardwareReset(bool, unsigned int);
    bool shouldHardwareCommandNooped();
    bool canSubmitCommandBuffer();
    void pauseSubmitCommandBuffer();
};
#undef XE_EXTERNAL
#undef XE_TRACE_METHOD
static_assert(sizeof(XeAccelCommandQueue) == sizeof(IOAccelCommandQueue));
OSDefineMetaClassAndStructors(XeAccelCommandQueue, IOAccelCommandQueue)
// Family2 25G342 0x4785a..0x478a1. Read only the three pinned fields.
// No layout assumption about the objects pointed to by the parent.
template<typename T> static T queueField(const void *queue, unsigned offset) {
    T value{};
    if (XE_ALLOW_LIVE_HW_START)
        __builtin_memcpy(&value, static_cast<const uint8_t *>(queue) + offset, sizeof(value));
    return value;
}
void *XeAccelCommandQueue::getOwningTask() const { return queueField<void *>(this, 0x570); }
void *XeAccelCommandQueue::getGPUTask() const { return queueField<void *>(this, 0x5b0); }
int XeAccelCommandQueue::getOwningTaskPid() const { return queueField<int>(this, 0x578); }
void XeAccelCommandQueue::affectedByHardwareReset(bool, unsigned int) {}
bool XeAccelCommandQueue::shouldHardwareCommandNooped() { return !canSubmitCommandBuffer(); }
bool XeAccelCommandQueue::canSubmitCommandBuffer() {
    return XE_ALLOW_LIVE_HW_START && !isInactive() && getOwningTask() && getGPUTask();
}
void XeAccelCommandQueue::pauseSubmitCommandBuffer() { if (XE_ALLOW_LIVE_HW_START) IOSleep(1); }

// These are x86_64 slot adapters, installed by verify.py. They are not
// declarations of Apple's private C++ return types. Only KDK-pinned
// layouts are accessed, with provider callbacks for task-specific state.
static xe::CounterBank<4> m1Counters;
class XeGraphics final : public IOGraphicsAccelerator2 {
    OSDeclareDefaultStructors(XeGraphics)
    xe::Device device;
    using D=xe::Diagnostic;
    xe::GraphicsDiag diag{};
    void report() {
        xe::GraphicsSnapshot snapshot{diag};
        if (platform) snapshot.pm=platform->pm;
        if (engine && platform) {
            auto stats=platform->compositor;
            snapshot.faults=stats.faults;
            snapshot.recovered=stats.recovered;
            snapshot.rebuilt=stats.rebuilt;
            snapshot.timeouts=platform->timeouts;
            using C=xe::Contexts;
            if (auto bank=engine->clients) {
                snapshot.capacity=C::capacity;
                snapshot.restored=bank->restored;
                snapshot.rejected=bank->refused;
                snapshot.faultAction=bank->lastFault.action;
                snapshot.faultExtra=bank->lastFault.extra;
                snapshot.faultReg=bank->lastFault.reg;
                snapshot.faultIpehr=bank->lastFault.ipehr;
                snapshot.faultVA=bank->lastFault.va;
                for (auto &s:bank->slots) {
                    if (s.state==C::Ready || s.state==C::Running) {
                        ++snapshot.active;
                        if (s.kind==C::Display) snapshot.displayID=C::first;
                    }
                    snapshot.quarantined+=s.state==C::Quarantined;
                    snapshot.banned+=s.state==C::Banned;
                    snapshot.submissions+=s.submissions;
                    snapshot.bells+=s.bells;
                }
            }
        }
        D::publish(snapshot,this,getProvider());
    }
    bool failed() { diag.fail(); report(); return false; }
    void displayStatus(bool bound,bool vbl) {
        if (platform && platform->display.status)
            platform->display.status(platform->display.fb,bound,vbl);
    }
    xe::Platform *platform = nullptr;
    XeEventMachine *machine = nullptr;
    struct Retirement {
        XeGraphics *graphics;
        XeEventMachine::Pending stamps{};
    };
    void serviceIRQ() {
        XE_FIRST("XeGFX: irq begin\n");
        DisplayLink link{};
        xe::DisplayEdges edges;
        Retirement batch{this};
        unsigned action=0, primary=0, rc6=0, mc6=0;
        {
            xe::Locked guard(device.gate);
            if (!platform || !platform->timer || !engine || !engine->active()) return;
            if (platform->irqActions<120) action=++platform->irqActions;
            if (action==2) XE_FIRST("XeGFX: irq 2 begin\n");
            auto events=device.events;
            events.receiver=&batch;
            events.display=&edges;
            platform->routes.dispatch(device.owner.io,[&] {
                return xe::interrupt(device.owner.io,*engine,*device.owner.space,events);
            });
            if (!platform->routes.enabled()) {
                auto last=platform->routes.last;
                XE_FIRST("XeGFX: irq masked reg=0x%x value=0x%x\n",last.reg,last.value);
            }
            if (action) {
                platform->primaryEdges+=edges.primary;
                primary=platform->primaryEdges;
                if ((action==16 || action==120) && platform->routes.enabled()) {
                    rc6=device.owner.io.read(0x138108);
                    mc6=device.owner.io.read(0x138048);
                }
            }
            if (edges.any()) {
                link=platform->display;
                link.fb->retain();
            }
        }
        // disconnect removes this event source outside device.gate and
        // waits for the workloop. Reentrant stop can invalidate platform.
        if (link.fb) {
            XE_FIRST("XeGFX: display IRQ\n");
            link.interrupt(link.fb,edges);
            link.fb->release();
            XE_FIRST("XeGFX: display returned\n");
        }
        XE_FIRST("XeGFX: irq ack returned\n");
        // Count completed workloop actions, not raw MSI or assumed VBlanks.
        if (action==2) XE_FIRST("XeGFX: irq 2 returned primary=%u\n",primary);
        if (action==16) XE_FIRST("XeGFX: irq 16 primary=%u frame=0x%x rc6=0x%x mc6=0x%x\n",primary,edges.frame,rc6,mc6);
        if (action==120) XE_FIRST("XeGFX: irq 120 primary=%u frame=0x%x rc6=0x%x mc6=0x%x\n",primary,edges.frame,rc6,mc6);
    }
    xe::Graphics *engine = nullptr;
    Family ops{};

public:
    void contextChanged() { report(); }
    XeEventMachine *timeline() const { return machine && machine->ready() ? machine:nullptr; }
    static uint64_t now() {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        return ns;
    }
    void watchSubmission(bool failedTimer=false) {
        auto t=now();
        uint64_t next=0;
        for (auto c:device.clients) if (c && c->space->inFlight()) {
            auto &as=*c->space;
            as.eachLane([&](unsigned,xe::Contexts::Slot &s) {
                if (!s.count || !s.front().deadline) return;
                if (failedTimer || t>=s.front().deadline || s.faulted) {
                    s.front().deadline=0;
                    ++platform->timeouts;
                    bool display=s.kind==xe::Contexts::Display;
                    if (display) ++platform->compositor.faults;
                    if (as.timeout(*engine,s.front().token)) {
                        if (display) { ++platform->compositor.recovered; ++platform->compositor.rebuilt; }
                        if (!as.inFlight()) c->reap();
                    } else diag.fail();
                    report();
                } else if (!next || s.front().deadline<next) next=s.front().deadline;
            });
        }
        if (next && platform->timer->setTimeoutMS(unsigned((next-t+999999)/1000000))!=kIOReturnSuccess)
            watchSubmission(true);
    }
    bool watchQueue() {
        auto timer=IOTimerEventSource::timerEventSource(this,[](OSObject *obj,IOTimerEventSource *) {
            auto g=static_cast<XeGraphics *>(obj);
            Retirement batch{g};
            xe::Locked guard(g->gate());
            auto p=g->platform;
            if (p && p->timer && g->engine) {
                g->watchSubmission();
                if (g->machine) g->machine->retire(batch.stamps);
            }
        });
        if (!timer) return false;
        if (device.source.loop->addEventSource(timer)!=kIOReturnSuccess) { timer->release(); return false; }
        // add/removeEventSource take the work loop gate. Publish the
        // timer separately, with the hardware master still masked.
        xe::Locked guard(device.gate);
        platform->timer=timer;
        diag.irq=device.source.mode;
        return true;
    }
    bool accepting() const {
        return platform && !platform->changingPower && !platform->restoring && platform->timer && platform->routes.enabled() &&
               engine && engine->ready();
    }
    void disconnect() {
        IOTimerEventSource *timer=nullptr;
        {
            xe::Locked guard(device.gate);
            if (platform) {
                timer=platform->timer;
                platform->timer=nullptr;
                platform->routes.disable(device.owner.io);
            }
        }
        if (timer) {
            timer->cancelTimeout();
            // stop() and teardownDevice() both disconnect. The first pass
            // detaches the timer before IRQSource releases its work loop.
            if (auto loop = device.source.loop) loop->removeEventSource(timer);
            timer->release();
        }
        device.disconnect();
    }
    bool prepareBoot(const xe::Boot &, Family, xe::Events,
                     decltype(xe::KernelMemory::pin), decltype(xe::KernelMemory::unpin));
    // Borrowed only while the device gate excludes shutdown.
    XeAccelSharedUserClient *owner(IOAccelShared2 *key) __attribute__((os_returns_not_retained)) {
        for (auto c:device.clients) if (c && c->owns(key)) return c;
        return nullptr;
    }
    IORecursiveLock *gate() const { return device.gate; }
    void scanoutPrepared(IOAccelResource2 *resource,bool prepared) {
        if (platform) platform->scanout.setPrepared(queueField<void *>(resource,0x40),prepared);
    }
    bool changeMapping(IOAccelMemoryMap *map,bool release) {
        xe::Locked guard(device.gate);
        // Null-shared resources use accelerator+0x150, never a client lane.
        // Do not walk user mappings or trust an arbitrary kernel descriptor.
        auto task=queueField<IOAccelTask *>(this,0x150);
        if (task && queueField<IOAccelTask *>(map,0x90)==task) {
            if (!platform || !device.owner.space) return false;
            auto &scan=platform->scanout;
            if (release) return !scan.owns(map) || scan.release(*device.owner.space,map);
            return platform->commitScanout(ops.ctx,scan,*device.owner.space,map,map->getGPUVirtualAddress());
        }
        for (auto c:device.clients) if (c && c->mapped(map,map->getGPUVirtualAddress())) return !release;
        return release;
    }
    // verify.py forwards this non-exported method through the Family2
    // vtable. IOService's provider loop is not the accelerator's loop.
    IOWorkLoop *getWorkLoop() const override;
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || engine || platform || !p || !xe::Bar0::matches(p)) return false;
        diag={};
        IOLog("XeGFX: start\n");
        report();
#if XE_ALLOW_LIVE_HW_START
#if XE_VA_VERIFIED
        if (!xe::publishVA(*this,true)) return failed();
#endif
        static const char *names[]={"oversized","bounds","malformed","excess","preemptions"};
        static const char *m1Names[]={"scheduled","rcs0_irq","ccs0_irq","bcs0_irq"};
        if (!m1Counters.publish(this,m1Names,"XeM1Counters") ||
            !xe::graphicsCounters.publish(this, xe::Counters::names) ||
            !xe::admission.publish(this,names,"XeQueueCounters")) return failed();
#endif
        if (!device.gate) device.gate = IORecursiveLockAlloc();
        if (!device.gate) return failed();
        auto lease = new xe::Platform;
        if (!lease) return failed();
        lease->diag=&diag;
#if XE_ALLOW_LIVE_HW_START
        if (!xe::XeAcquireMTL7D55V1(p,this,*lease)) {
            if (lease->display.fb) lease->display.fb->release();
            delete lease;
            IOLog("XeGFX: acquire failed step=%u\n",diag.step);
            return failed();
        }
#endif
        platform = lease;
        auto rollback=[&] {
            if (platform) teardownDevice(nullptr);
            return failed();
        };
        if (!lease->valid() || !prepareBoot(lease->image,lease->family,lease->events,
                                            lease->pin,lease->unpin)) return rollback();
        device.memory.provider=p;
        auto &owner=device.owner;
        report();
        IOLog("XeGFX: owner + GT0 reset\n");
        if (!owner.acquire(device.memory.allocator(),lease->image)) return rollback();
        diag.guc=2;
        report();
        IOLog("XeGFX: GT0 upload + CT\n");
        engine=new xe::Graphics(owner.io);
        if (!engine || !engine->attachPower(lease->power) || !engine->start(owner.boot,&diag) ||
            !engine->awaitPrimary()) return rollback();
        IOLog("XeGFX: guc0_status=0x%x GT1 + SLPC\n",diag.gt[0].status);
        if (!engine->activate()) return rollback();
        diag.guc=4;
        diag.mark(D::IRQ);
        report();
        IOLog("XeGFX: guc1_status=0x%x IRQ prepare\n",diag.gt[1].status);
        bool prepared=lease->routes.prepare(owner.io);
        diag.route=lease->routes.last;
        if (!prepared) return rollback();
        diag.mark(D::FamilyStart);
        report();
        IOLog("XeGFX: Family2 start IRQ masked\n");
        if (!IOGraphicsAccelerator2::start(p)) return rollback();
        IOLog("XeGFX: Family2 ready IRQ arm\n");
        diag.mark(D::IRQ);
        bool listening=device.listen(this, [](OSObject *obj, IOInterruptEventSource *, int) {
                static_cast<XeGraphics *>(obj)->serviceIRQ();
            }) && watchQueue();

        bool enabled;
        {
            xe::Locked guard(device.gate);
            enabled=listening && lease->routes.enable(owner.io);
            diag.route=lease->routes.last;
            if (enabled) {
                displayStatus(true,true);
                diag.mark(D::Online);
                report();
            }
        }
        if (!enabled) {
            // A completed superclass start needs its matching stop.
            disconnect();
            IOGraphicsAccelerator2::stop(p);
            return rollback();
        }
        IOLog("XeGFX: register route_reg=0x%x val=0x%x\n",diag.route.reg,diag.route.value);
        registerService();
        IOLog("XeGFX: online\n");
        return true;
    }
    IOReturn setPowerState(unsigned long ordinal, IOService *target) override {
        XE_FIRST("XeGFX: power %lu\n",ordinal);
        if (!XE_ALLOW_LIVE_HW_START || target!=this || !device.gate) return kIOReturnNotReady;
        Retirement batch{this};
        xe::Locked guard(device.gate);
        if (!engine || !platform || ordinal>platform->power.onOrdinal) return kIOReturnBadArgument;
        if (platform->changingPower) return kIOReturnBusy;
        // StopFlips can complete a cancelled Family2 transaction. Keep a
        // service reference across the unlocked call and recheck teardown.
        auto panelPower=[&](unsigned value) {
            auto lease=platform;
            auto fb=lease->display.fb;
            lease->changingPower=true;
            fb->retain();
            IORecursiveLockUnlock(device.gate);
            auto status=fb->setAttribute(kIOPowerAttribute,value);
            fb->release();
            IORecursiveLockLock(device.gate);
            if (platform!=lease || !engine) return false;
            lease->changingPower=false;
            return status==kIOReturnSuccess;
        };
        auto &owner=device.owner;
        auto error=[&]() { failed(); return kIOReturnIOError; };
        if (ordinal<platform->power.onOrdinal) {
            if (engine->suspended()) return diag.failure ? kIOReturnIOError : IOPMAckImplied;
            diag.mark(D::Sleep);
            if (!engine->drain([&] {
                    if (device.events.clients) device.events.clients(&batch,0);
                },[](unsigned ms){ IOSleep(ms); })) {
                platform->pm.error=xe::SleepPCI::Drain;
                return error();
            }
            if (!platform->transition || !panelPower(0))
                return error();
            displayStatus(true,false);
            platform->routes.disable(owner.io);
            if (!engine->sleep() || !platform->transition(platform->family.ctx,platform->pm,diag.pci,false))
                return error();

        } else if (engine->suspended()) {
            platform->restoring=true;
            diag.mark(D::Resume);
            report();
            if (!platform->transition || !platform->transition(platform->family.ctx,platform->pm,diag.pci,true) ||
                !panelPower(1)) return error();
            if (!platform->scanout.resume(*owner.space) || !engine->resume(owner.boot,owner.space->root())) return error();
            if (!engine->awaitPrimary() || !engine->activate()) { engine->stop(); return error(); }
            diag.guc=4;
            diag.mark(D::IRQ);
            bool enabled=platform->routes.enable(owner.io);
            diag.route=platform->routes.last;
            if (!enabled) { engine->stop(); return error(); }
            diag.mark(D::Resume);
            displayStatus(true,true);
        } else if (!engine->active()) {
            // A failed park/reset must never be acknowledged as a wake.
            return kIOReturnNotReady;
        }
        if (ordinal==platform->power.onOrdinal && platform->restoring) {
            if (!engine->ready() || !panelPower(2))
                return error();
            ++diag.wakes;
            platform->restoring=false;
            diag.mark(D::Resume);
        }
        report();
        return IOPMAckImplied;
    }
    void stop(IOService *p) override {
        diag.mark(D::Stop);
        report();
        disconnect();
        if (engine) IOGraphicsAccelerator2::stop(p);
        teardownDevice(nullptr);
    }
    using IOGraphicsAccelerator2::newUserClient;
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **outClient) override {
        XE_FIRST("XeGFX: newUserClient type=%u\n",type);
        if (type==4) XE_FIRST("XeGFX: open type=4\n");
        auto result=openClient(task,security,type,outClient);
        if (type==4) XE_FIRST("XeGFX: opened type=4 result=0x%x\n",result);
        return result;
    }
    IOReturn openClient(task_t task,void *security,UInt32 type,IOUserClient **outClient) {
        if (!outClient) return kIOReturnBadArgument;
        *outClient = nullptr;
        if (!XE_ALLOW_LIVE_HW_START) return kIOReturnNotReady;
        if (type==5) XE_FIRST("XeGFX: open type=5\n");
        if (type==6) XE_FIRST("XeGFX: open type=6\n");
        if (type==8) XE_FIRST("XeGFX: open type=8\n");
        bool privileged=false;
        if (type==4 || type==6) {
            if (!task) return kIOReturnBadArgument;
            auto value=IOUserClient::copyClientEntitlement(task,"com.apple.private.iomfb.set-block-client-profile");
            auto profile=OSDynamicCast(OSString,value);
            privileged=profile && profile->isEqualTo("windowserver");
            if (value) value->release();
        }
        if (!xe::allowClient(type,privileged)) {
            XE_FIRST("XeGFX: unsupported open type=%u\n",type);
            return type==4 ? kIOReturnNotPrivileged : kIOReturnUnsupported;
        }
        xe::Platform *lease=nullptr;
        {
            xe::Locked guard(device.gate);
            if (!platform || platform->changingPower || !engine || !engine->ready()) return kIOReturnNotReady;
            lease=platform;
            if (type==4 && !lease->scanout.ready()) return kIOReturnNotReady;
            if (type==6) {
                // Reserve an address space as well as a GuC ID. Account for
                // overlapping superclass opens before dropping the gate.
                unsigned used=lease->opening[privileged];
                for (auto c:device.clients) if (c && c->space->display==privileged) ++used;
                if (used>=(privileged ? 1u:xe::Contexts::capacity-1)) return kIOReturnNoResources;
                ++lease->opening[privileged];
            }
        }
        auto result=IOGraphicsAccelerator2::newUserClient(task, security, type, outClient);
        if (type==6) {
            xe::Locked guard(device.gate);
            if (platform==lease) {
                --lease->opening[privileged];
                if (result==kIOReturnSuccess && *outClient)
                    for (auto c:device.clients) if (c && c==*outClient) {
                        if (!c->space->ownerTask && task) {
                            task_reference(task);
                            c->space->ownerTask=task;
                        }
                        c->space->display=privileged;
                    }
            }
        }
        if (type==5) XE_FIRST("XeGFX: opened type=5 result=0x%x\n",result);
        if (type==6) XE_FIRST("XeGFX: opened type=6 result=0x%x ws=%u\n",result,unsigned(privileged));
        if (type==8) XE_FIRST("XeGFX: opened type=8 result=0x%x\n",result);
        return result;
    }
    UInt32 tmpTotalVRAM();
    UInt64 totalTextureMemory();
    void *getStampMemory(unsigned int *);
    void populateAccelConfig(IOAccelConfig *);
    bool configureDevice(IOPCIDevice *);
    void teardownDevice(IOPCIDevice *);
    XeAccelDevice *newDevice();
    XeAccelSharedUserClient *newSharedUserClient();
    XeAccelCommandQueue *newCommandQueue();
    void *newEventMachine();
    void *createUserGPUTask();
    void *createKernelGPUTask();
    void *newDisplayMachine();
    void *newDisplayPipe();
    void *newGLContext();
    void *newCLContext();
    void *newSurface();
    void *new2DContext();
    void *newVideoContext();
    void *newSysMemory();
    void *newVidMemory();
    void *newResource();
    void *newMemoryMap();
};
// UMA has no dedicated VRAM. Family2 0x40158 computes page-aligned
// 3/4 of its wired memory budget, matching ICL 0x24658's texture ratio.
UInt32 XeGraphics::tmpTotalVRAM() { return 0; }
UInt64 XeGraphics::totalTextureMemory() {
    return XE_ALLOW_LIVE_HW_START ? IOGraphicsAccelerator2::getMaxSingleSysMemorySize() : 0;
}
void *XeGraphics::getStampMemory(unsigned int *offset) {
    if (!offset || !platform) return nullptr;
    *offset = 0;
    return platform->stamps;
}
void XeGraphics::populateAccelConfig(IOAccelConfig *config) {
    if (XE_ALLOW_LIVE_HW_START) xe::populateConfig(config);
}
bool XeGraphics::prepareBoot(const xe::Boot &image, Family family, xe::Events events,
                             decltype(xe::KernelMemory::pin) pin, decltype(xe::KernelMemory::unpin) unpin) {
    if (!XE_ALLOW_LIVE_HW_START || engine || device.events.ctx || !image.css || !image.ctGGTT || !image.quiesce ||
        !family.stage || !family.mode || !family.resolve) return false;
    if (!pin || !unpin || !events.stamp || !events.wake) return false;
    device.events = events;
    device.events.retired = [](void *ctx, uint64_t token) {
        auto &batch=*static_cast<Retirement *>(ctx);
        auto g=batch.graphics;
        // produced only programs the pending plane. It never enters Family2.
        auto &link=g->platform->display;
        link.produced(link.fb, token);
        if (g->machine) g->machine->retire(batch.stamps);
    };
    device.memory.context = events.ctx;
    device.memory.pin = pin;
    device.memory.unpin = unpin;
    device.events.clients=[](void *ctx,unsigned mask) {
        auto &batch=*static_cast<Retirement *>(ctx);
        auto g=batch.graphics;
        for (auto c:g->device.clients) if (c) {
            c->space->eachLane([&](unsigned lane,xe::Contexts::Slot &slot) {
                if (mask && !(mask&xe::Contexts::irqMask(slot.kind))) return;
                while (slot.count) {
                    auto token=slot.front().token;
                    auto event=slot.front().event;
                    if (!c->space->complete(*g->engine,token)) break;
                    if (mask && event) {
                        m1Counters.add(unsigned(slot.kind));
                        XE_FIRST_KIND(slot.kind,"XeGFX: user IRQ retired lane=%u kind=%u token=%u stamp=%u\n",
                                      lane,unsigned(slot.kind),token,event);
                    }
                    if (!c->space->inFlight()) c->reap();
                    if (c->space->display && !event) {
                        g->device.events.retired(ctx,token);
                        g->device.events.wake(g->device.events.ctx,token);
                    }
                }
            });
        }
        g->watchSubmission();
        if (g->machine) g->machine->retire(batch.stamps);
    };
    ops = family;
    return true;
}
bool XeGraphics::configureDevice(IOPCIDevice *) {
    // 25G342 0x3aa28 holds the accelerator lock. No work loop
    // dependencies, firmware waits or hardware programming under it.
    bool ok=XE_ALLOW_LIVE_HW_START && engine && engine->ready() && platform &&
            !platform->timer && !platform->routes.enabled();
    if (XE_ALLOW_LIVE_HW_START) IOLog("XeGFX: configure ready=%u\n",unsigned(ok));
    return ok;
}
void XeGraphics::teardownDevice(IOPCIDevice *) {
    if (XE_ALLOW_LIVE_HW_START && platform)
        IOLog("XeGFX: teardown step=%u guc0_status=0x%x guc1_status=0x%x route_reg=0x%x val=0x%x\n",
              diag.step,diag.gt[0].status,diag.gt[1].status,diag.route.reg,diag.route.value);
    disconnect();
    xe::Locked guard(device.gate);
    if (engine) engine->stop();
    for (auto c:device.clients) if (c) c->shutdown();
    // No confirmed DMA stop. Preserve the backing address spaces and pins.
    for (auto c:device.clients) if (c) { diag.fail(); return; }
    delete engine;
    engine = nullptr;

    ops = {};
    device.owner.release();
    device.events = {};
    device.memory.provider = nullptr;
    device.memory.context = nullptr;
    device.memory.pin = nullptr;
    device.memory.unpin = nullptr;
    if (machine) machine->release();
    machine = nullptr;
    displayStatus(false,false);
    auto lease = platform;
    platform = nullptr;
    if (lease && lease->display.fb) lease->display.fb->release();
    if (lease && lease->release) lease->release(lease->events.ctx);
    if (lease) {
        delete lease;
        if (XE_ALLOW_LIVE_HW_START) IOLog("XeGFX: teardown done\n");
    }
}
XeAccelDevice *XeGraphics::newDevice() { return new XeAccelDevice; }
XeAccelSharedUserClient *XeGraphics::newSharedUserClient() {
    xe::Locked guard(device.gate);
    if (!XE_ALLOW_LIVE_HW_START || !engine || !engine->ready()) return nullptr;
    for (unsigned i=0;i<xe::Contexts::capacity;++i) if (!device.clients[i]) {
        auto c=new XeAccelSharedUserClient;
        if (c) {
            c->gate=device.gate;
            c->space=device.owner.clientSpace(i);
            c->gpu=engine;
            c->slot=&device.clients[i];
            c->ops=ops;
        }
        return c;
    }
    return nullptr;
}
XeAccelCommandQueue *XeGraphics::newCommandQueue() { return new XeAccelCommandQueue; }
void *XeGraphics::newEventMachine() {
    xe::Locked guard(device.gate);
    if (!XE_ALLOW_LIVE_HW_START || !platform || machine) return nullptr;
    machine = new XeEventMachine;
    if (machine) {
        machine->page = platform->stamps;
        machine->page->retain();
        machine->retain(); // IRQ owner, released after disconnect
    }
    return machine;
}
void *XeGraphics::createUserGPUTask() {
    xe::Locked guard(device.gate);
    if (!XE_ALLOW_LIVE_HW_START || !platform || !machine || !machine->ready()) return nullptr;
    return xe::newUserTask<IORangeAllocator>([this](IORangeAllocator **ranges) {
        return XeTask::create(this,ranges);
    });
}
void *XeGraphics::createKernelGPUTask() {
    xe::Locked guard(device.gate);
    return XE_ALLOW_LIVE_HW_START && platform && machine && machine->ready()
        ? XeTask::create(this, platform->ranges) : nullptr;
}
void *XeGraphics::newDisplayMachine() {
    XE_FIRST("XeGFX: newDisplayMachine\n");
    if (!XE_ALLOW_LIVE_HW_START || !ops.mode) return nullptr;
    auto displayMachine = new XeDisplayMachine;
    if (displayMachine) displayMachine->ops = ops;
    return displayMachine;
}
void *XeGraphics::newDisplayPipe() {
    XE_FIRST("XeGFX: newDisplayPipe\n");
    if (!XE_ALLOW_LIVE_HW_START || !engine) return nullptr;
    auto pipe = new XeDisplayPipe;
    if (pipe) pipe->ops = ops;
    return pipe;
}
void *XeGraphics::newGLContext() { return nullptr; }
void *XeGraphics::newCLContext() { return nullptr; }
void *XeGraphics::newSurface() { return nullptr; }
void *XeGraphics::new2DContext() { return nullptr; }
void *XeGraphics::newVideoContext() { return nullptr; }
class XeSysMemory final : public IOAccelSysMemory {
    OSDeclareDefaultStructors(XeSysMemory)
};
OSDefineMetaClassAndStructors(XeSysMemory, IOAccelSysMemory)
void *XeGraphics::newSysMemory() { return XE_ALLOW_LIVE_HW_START ? new XeSysMemory : nullptr; }
void *XeGraphics::newVidMemory() { return nullptr; }
// ICL 25G342 slot adapters only. Unsupported paging/aperture operations
// must never publish a mapping. Pair each Family2 prepare with complete.
class IOSurfaceRoot {
public:
    OSObject *lookupSurface(unsigned,task_t);
};
class IOSurface {
public:
    IOSurfaceRoot *getIOSurfaceRoot() const;
    unsigned getSurfaceID() const;
    IOMemoryDescriptor *getMemoryDescriptor() const;
    unsigned getPixelFormat() const;
    unsigned getPlaneCount() const;
    uint64_t getWidth() const;
    uint64_t getHeight() const;
    uint64_t getBytesPerRow() const;
    unsigned getBytesPerElement() const;
    uint64_t getAllocSize() const;
    uint64_t getAllocOffset() const;
    uint64_t getPlaneWidth(unsigned) const;
    uint64_t getPlaneHeight(unsigned) const;
    uint64_t getPlaneBytesPerRow(unsigned) const;
    unsigned getPlaneBytesPerElement(unsigned) const;
    uint64_t getPlaneOffset(unsigned) const;
    bool validLayout(uint64_t bytes,XeSurfaceLayout *out=nullptr) const {
        if (getAllocOffset() || getAllocSize()!=bytes) return false;
        XeSurfaceLayout layout{};
        layout.width=getWidth();
        layout.height=getHeight();
        layout.bytes=bytes;
        layout.planes=getPlaneCount();
        switch (getPixelFormat()) {
            // XeMTL opaque four-byte tiles. Geometry does not grant scanout.
            case 0: layout.format=XeRGB10A2; layout.tile4=1; break;
            case 0x42475241: layout.format=XeBGRA8; break; // BGRA
            case 0x52474241: layout.format=XeRGBA8; break; // RGBA
            case 0x52476841: layout.format=XeRGBA16F; break; // RGhA
            case 0x52313646: case 0x4c303068: layout.format=XeR16F; break; // R16F / L00h
            case 0x4c303038: layout.format=XeL008; break;
            case 0x32433038: layout.format=Xe2C08; break;
            case 0x6c313072: layout.format=XeRGB10A2; break; // l10r
            case 0x34323076: layout.format=XeNV12; break; // 420v
            case 0x78343230: layout.format=XeP010; break; // x420
            default: return false;
        }
        if (layout.format==XeNV12 || layout.format==XeP010) {
            if (layout.planes!=2) return false;
            for (unsigned i=0;i<2;++i)
                layout.plane[i]={getPlaneWidth(i),getPlaneHeight(i),getPlaneBytesPerElement(i),
                                 getPlaneBytesPerRow(i),getPlaneOffset(i)};
        } else {
            if (layout.planes) return false;
            layout.planes=1;
            layout.plane[0]={layout.width,layout.height,getBytesPerElement(),getBytesPerRow(),0};
        }
        if (!xeValidSurface(&layout)) return false;
        if (out) *out=layout;
        return true;
    }
};
uint64_t XeAccelSharedUserClient::stage(Slot &first,uint64_t root,uint64_t token) {
    Family::Offer offer{};
    if (first.surface && space->display && gpu->clients && unsigned(space->lane)<xe::Contexts::capacity) {
        auto &bank=*gpu->clients;
        auto &reader=bank.slots[space->lane];
        auto surface=reinterpret_cast<const IOSurface *>(first.surface);
        if (reader.kind==xe::Contexts::Display && reader.owner==root && reader.last==token &&
            reader.waitingOn<xe::Contexts::capacity && reader.access[0]==first.backing()) {
            auto &writer=bank.slots[reader.waitingOn];
            if (writer.state==xe::Contexts::Running && writer.primaryWrite &&
                writer.access[0]==reader.access[0] && writer.surface==first.surface && writer.last<token &&
                surface->validLayout(first.backing()->getLength(),&offer.layout) &&
                offer.layout.tile4 && offer.layout.format==XeRGB10A2 &&
                offer.layout.width==2880 && offer.layout.height==1920 &&
                offer.layout.plane[0].pitch==11520) {
                offer.key={surface->getSurfaceID(),writer.last};
                offer.memory=surface->getMemoryDescriptor();
                offer.owner=first.surface;
            }
        }
    }
    return ops.stage(ops.hardware,first.backing(),root,token,offer);
}

class XeAccelResource final : public IOAccelResource2 {
    OSDeclareDefaultStructors(XeAccelResource)
public:
    using IOAccelResource2::init;
    bool init(IOGraphicsAccelerator2 *, IOAccelShared2 *, unsigned);
    bool allocMemory(IOAccelShared2 *);
    bool initialize(IOAccelNewResourceArgs *, unsigned long long);
    bool prepare();
    void complete();
    void free() override;
    XeGraphics *graphics = nullptr;
    IOAccelShared2 *key = nullptr;
    unsigned depth = 0;
    bool initialized = false, surfaceChild = false, framebuffer = false;
    unsigned rebuildPagingBuffer();
    unsigned getLevelOffset(unsigned char, unsigned char, int *);
    unsigned getBackingLevelOffset(unsigned char, unsigned char, int *);
    void calculateIOSurfaceDeviceCacheVRAMBytes(unsigned long long *, unsigned long long *);
    unsigned addToAperture();
    void removeFromAperture();
    IOMemoryDescriptor *getApertureMemoryDescriptor(unsigned long long *);
};
OSDefineMetaClassAndStructors(XeAccelResource, IOAccelResource2)
bool XeAccelResource::init(IOGraphicsAccelerator2 *g, IOAccelShared2 *k, unsigned type) {
    // 25G342 IOAccelDisplayPipe::init (0x494ba) requests this internal
    // resource before registering notifications. Its shared key is null.
    if (!k && type==0x40) XE_FIRST("XeGFX: internal resource init\n");
    if (!XE_ALLOW_LIVE_HW_START || !g || !IOAccelResource2::init(g, k, type)) return false;
    graphics = OSDynamicCast(XeGraphics, g);
    key = k;
    surfaceChild=type==0x82;
    framebuffer=!k && type==0x40;
    if (!k && type==0x40) XE_FIRST("XeGFX: internal resource returned ok=%u\n",unsigned(graphics!=nullptr));
    return graphics != nullptr;
}
bool XeAccelResource::allocMemory(IOAccelShared2 *k) {
    bool ok=graphics && k==key && IOAccelResource2::allocMemory(k);
    if (key) XE_FIRST("XeGFX: user allocMemory ok=%u\n",unsigned(ok));
    return ok;
}
bool XeAccelResource::initialize(IOAccelNewResourceArgs *args, unsigned long long bytes) {
    bool ok=graphics && !initialized && IOAccelResource2::initialize(args,bytes);
    if (key) XE_FIRST("XeGFX: user initialize bytes=%llu ok=%u\n",bytes,unsigned(ok));
    if (ok) initialized=true;
    return ok;
}
bool XeAccelResource::prepare() {
    if (key) XE_FIRST("XeGFX: resource prepare enter graphics=%u initialized=%u depth=%u\n",
                      unsigned(graphics!=nullptr),unsigned(initialized),depth);
    auto fail=[this](const char *why) {
        if (key) XE_FIRST("XeGFX: resource prepare failed=%s\n",why);
        return false;
    };
    if (!graphics) return fail("graphics");
    if (key && !initialized) return fail("initialize");
    if (depth == ~0u) return fail("depth");
    // The Family2 accelerator lock is outermost. Its prepare can reenter
    // XeMemoryMap::commitIntoGPUPageTable. Never carry device.gate across it.
    if (key) {
        XeAccelSharedUserClient *c;
        {
            xe::Locked guard(graphics->gate());
            c=graphics->owner(key);
            if (!c) return fail("owner");
            c->retain();
        }
        bool ready=c->prepare(key,this);
        c->release();
        if (!ready) return fail("shared");
    }
    bool prepared=IOAccelResource2::prepare();
    xe::Locked guard(graphics->gate());
    if (framebuffer) XE_FIRST("XeGFX: framebuffer prepare ok=%u\n",unsigned(prepared));
    if (!prepared) {
        if (auto c=graphics->owner(key)) c->complete(this);
        return fail("family");
    }
    ++depth;
    if (framebuffer && depth==1) graphics->scanoutPrepared(this,true);
    return true;
}
void XeAccelResource::complete() {
    if (!depth) return;
    {
        xe::Locked guard(graphics->gate());
        --depth;
        if (framebuffer && !depth) graphics->scanoutPrepared(this,false);
        if (auto c=graphics->owner(key)) c->complete(this);
    }
    IOAccelResource2::complete();
}
void XeAccelResource::free() {
    while (depth) complete();
    IOAccelResource2::free();
}
// Family2 0x243cf. The task owner resolves the validated range. Never
// interpret IOAccelVidMemory (+0x88) as an IOMemoryDescriptor.
bool XeAccelSharedUserClient::prepare(IOAccelShared2 *k, IOAccelResource2 *r) {
    Family::Range range{};
    auto fail=[](const char *why) {
        XE_FIRST("XeGFX: shared prepare failed=%s\n",why);
        return false;
    };
    // Family2 serializes the resource. Retain everything needed across VM
    // faults independently of the client slot, which shutdown can revoke.
    struct Pending {
        IOMemoryDescriptor *source=nullptr;
        OSObject *surface=nullptr;
        IODMACommand *dma=nullptr;
        ~Pending() {
            xe::WiredDMA::drop(dma);
            if (surface) surface->release();
            if (source) source->release();
        }
    } pending;
    xe::Locked lookup(gate);
    XE_FIRST("XeGFX: shared prepare enter owns=%u\n",unsigned(owns(k)));
    if (!owns(k)) return fail("owner");
    if (!ops.resolve || !ops.resolve(ops.ctx,k,r,range)) return fail("resolve");
    if (!range.bytes || (range.surface && range.descriptor)) return fail("range");
    auto d = range.surface ? range.surface->getMemoryDescriptor() : range.descriptor;
    if (!d) return fail("descriptor");
    auto resource=OSDynamicCast(XeAccelResource,r);
    if (!resource) return fail("class");
    OSObject *surfaceOwner=nullptr;
    if (resource->surfaceChild) {
        // KDK 25G342 newResourceWithIOSurface (22a27,22a3e,22acc) and
        // newResourceWithIOSurfaceDeviceCache (22790,2285e). Only follow
        // the family-owned parent/cache pair for this resource type.
        auto parent=OSDynamicCast(XeAccelResource,queueField<OSObject *>(r,0xe0));
        if (!parent || parent->key || parent->graphics!=resource->graphics) return fail("parent");
        auto cache=queueField<OSObject *>(parent,0xe0);
        if (!cache || !cache->metaCast("IOSurfaceDeviceCache") ||
            queueField<IOAccelResource2 *>(cache,0x20)!=parent) return fail("cache");
        auto obj=queueField<OSObject *>(cache,0x10);
        if (!obj || !obj->metaCast("IOSurface")) return fail("surface");
        auto surface=reinterpret_cast<const IOSurface *>(obj);
        if (surface->getMemoryDescriptor()!=d || !surface->validLayout(range.bytes)) return fail("layout");
        auto root=surface->getIOSurfaceRoot();
        if (!root || !xe::authorizedSurface(static_cast<task_t>(space->ownerTask),
                surface->getSurfaceID(),obj,
                [root](unsigned id,task_t task){ return root->lookupSurface(id,task); },
                [](OSObject *held){ held->release(); })) return fail("authorization");
        surfaceOwner=obj;
    }
    if (auto entry=find(r)) {
        if (entry->backing()!=d || entry->surface!=surfaceOwner) return fail("backing");
        return entry->mapping.prepare(*space,r,range.va,range.bytes,{entry,nullptr,nullptr,nullptr});
    }
    bool sealed=!space->display && xe::sealed::reserved(range.va);
    if (sealed && (surfaceOwner || range.bytes>12288)) return fail("sealed-range");
    if (d->getLength()!=range.bytes) return fail("length");
    d->retain();
    pending.source=d;
    if (surfaceOwner) surfaceOwner->retain();
    pending.surface=surfaceOwner;
    lookup.unlock();

    // Never fault in user pages or auto-prepare DMA under device.gate.
    xe::sealed::Proof proof{};
    if (sealed) {
        IOBufferMemoryDescriptor *copy=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,kIODirectionInOut,
                                                                  range.bytes,0x3ffffffff000ULL);
        if (!copy) return fail("sealed-copy");
        auto dst=copy->getBytesNoCopy();
        if (xe::WiredDMA::snapshot(pending.source,dst,range.bytes))
            proof=xe::sealed::verify(range.va,dst,range.bytes);
        if (proof.mask) {
            xeFlushLines(dst,range.bytes);
            xeFlushFence();
            pending.dma=xe::WiredDMA::bind(copy,range.bytes);
        }
        copy->release();
        if (!proof.mask) return fail("sealed-proof");
    } else pending.dma=xe::WiredDMA::bind(pending.source,range.bytes);
    if (!pending.dma) return fail("dma");

    xe::Locked guard(gate);
    if (!owns(k) || find(r)) return fail("owner-changed");
    Slot *entry=nullptr;
    for (auto &s:slots) if (!s.dma) { entry=&s; break; }
    if (!entry && !(entry=slots.grow())) return fail("slots");
    entry->dma=pending.dma;
    pending.dma=nullptr;
    bool prepared=entry->mapping.prepare(*space,r,range.va,range.bytes,{entry,
        [](void *ptr,unsigned bytes) {
            return static_cast<Slot *>(ptr)->backing()->getLength()==bytes;
        },[](void *ptr,unsigned offset)->uint64_t {
            auto &c=*static_cast<Slot *>(ptr);
            return xe::WiredDMA::page(c.dma,offset);
        },[](void *ptr) {
            auto &c=*static_cast<Slot *>(ptr);
            xe::WiredDMA::drop(c.dma);
            if (c.surface) c.surface->release();
            c.surface=nullptr;
        }},proof.kind,proof.mask);
    XE_FIRST("XeGFX: user prepare program=%u size=%u ok=%u\n",unsigned(proof.kind),range.bytes,unsigned(prepared));
    if (proof.mask) XE_FIRST("XeGFX: sealed program=%u size=%u ok=%u\n",unsigned(proof.kind),range.bytes,unsigned(prepared));
    if (!prepared) {
        // Backing::import consumes the pin even on failure. Earlier errors
        // leave it here for Pending to unwind outside the gate.
        pending.dma=entry->dma;
        entry->dma=nullptr;
        return fail("mapping");
    }
    entry->surface=pending.surface;
    pending.surface=nullptr;
    return true;
}
// Family2 +0xa30 (45e7a) delegates to +0x9f0 (45e72), which returns null.
// Like ICL 2ab80, pass the actual list shmem to the three-argument initializer.
IOAccelSegmentResourceList *XeAccelCommandQueue::parseSegmentList(IOAccelShared2 *shared,
        const IOAccelSegmentResourceListHeader *header,IOAccelDeviceShmem *shmem) {
    if (!XE_ALLOW_LIVE_HW_START || shared!=queueField<IOAccelShared2 *>(this,0x5b8)) return nullptr;
    auto list=xe::parseFamilyList<IOAccelSegmentResourceList>(shared,header,shmem);
    XE_FIRST("XeGFX: parseSegmentList ok=%u\n",unsigned(list!=nullptr));
    return list;
}
// Family2 45c34..45c62 brackets slot a00 with list prepare/complete.
// 33c30..33c50 walks a kernel-owned array of prepared resource pointers.
void XeAccelCommandQueue::processSegmentKernelCommands(IOAccelSegmentResourceList *list,
        const IOAccelKernelCommand *a, const IOAccelKernelCommand *b) {
    if (!XE_ALLOW_LIVE_HW_START) return;
    auto items=list ? queueField<IOAccelResource2 **>(list,0x10):nullptr;
    auto count=list ? queueField<uint32_t>(list,0xc):0;
    auto first=xe::firstPrepared(items,count);
    auto r=first<count ? OSDynamicCast(XeAccelResource,items[first]):nullptr;
    bool canSubmit=canSubmitCommandBuffer();
    {
        xe::Locked guard(r && r->graphics ? r->graphics->gate():nullptr);
        auto c=r && r->graphics ? r->graphics->owner(r->key):nullptr;
        bool ownerMatch=c && c->space->ownerTask==getOwningTask();
        bool sharedMatch=r && r->key && r->key==queueField<IOAccelShared2 *>(this,0x5b8);
        XE_FIRST("XeGFX: segment enter count=%u canSubmit=%u depth=%u ownerTask=%u shared=%u\n",
                 count,unsigned(canSubmit),r ? r->depth:0,unsigned(ownerMatch),unsigned(sharedMatch));
        if (canSubmit && r && r->graphics && r->depth && ownerMatch && sharedMatch &&
            r->graphics->accepting() && a && uintptr_t(b)>uintptr_t(a)) {
            auto cursor=reinterpret_cast<const uint8_t *>(a);
            auto remaining=uintptr_t(b)-uintptr_t(a);
            bool ok=xe::walkCommands(cursor,remaining,[&](const void *data,unsigned bytes,unsigned opcode) {
                int previous=c->space->lane;
                auto timeline=r->graphics->timeline();
                bool user=!c->space->display || opcode==XeBatchExecOpcode;
                unsigned stamp=user && timeline ? timeline->getStamp(0)+1:0;
                if (user && !stamp) return false;
                c->space->familyStamp=stamp;
                bool submitted=false;
                if (opcode==XeBatchExecOpcode) {
                    XeBatchExec cmd;
                    __builtin_memcpy(&cmd,data,sizeof(cmd));
                    submitted=c->execute(cmd,items,count);
                } else {
                    IOAccelResource2 *compact[XeMaxResources]={r};
                    unsigned n=opcode==2 ? 1:xe::unpackFamilyList(items,count,compact);
                    submitted=n && c->submit(compact,n,data,static_cast<const uint8_t *>(data)+bytes);
                }
                c->space->familyStamp=0;
                if (!submitted) {
                    XE_FIRST("XeGFX: segment rejected capacity=%u bytes=%u lane=%d\n",count,bytes,c->space->lane);
                    return false;
                }
                if (user) {
                    // 45394/45426/4544b: Family2 copies this queue event to
                    // BlockFence+0x68 after process_command_buffer returns.
                    m1Counters.add(0);
                    timeline->incrementStamp(0);
                    timeline->setEventStamp(0,reinterpret_cast<IOAccelEvent *>(reinterpret_cast<uint8_t *>(this)+0x5c8));
                    timeline->logCommandSubmission(0);
                }
                auto kind=c->gpu->clients->slots[c->space->lane].kind;
                XE_FIRST_KIND(kind,"XeGFX: segment capacity=%u bytes=%u engine=%u submitted=1 lane=%d\n",
                              count,bytes,unsigned(kind),c->space->lane);
                if (previous!=c->space->lane) r->graphics->contextChanged();
                c->space->arm(XeGraphics::now()+1000000000ull);
                return true;
            });
            r->graphics->watchSubmission();
            if (ok) return;
        }
    }
    // Family2 45c88 reports a failed resource prepare through this field.
    IOReturn error = kIOReturnNotReady;
    __builtin_memcpy(reinterpret_cast<uint8_t *>(this)+0x610, &error, sizeof(error));
}
unsigned XeAccelResource::rebuildPagingBuffer() { return 0; }
unsigned XeAccelResource::getLevelOffset(unsigned char, unsigned char, int *n) {
    if (n) *n = 0;
    return 0;
}
unsigned XeAccelResource::getBackingLevelOffset(unsigned char a, unsigned char b, int *n) {
    return getLevelOffset(a, b, n);
}
void XeAccelResource::calculateIOSurfaceDeviceCacheVRAMBytes(unsigned long long *a, unsigned long long *b) {
    if (a) *a = 0;
    if (b) *b = 0;
}
unsigned XeAccelResource::addToAperture() { return 0; }
void XeAccelResource::removeFromAperture() {}
IOMemoryDescriptor *XeAccelResource::getApertureMemoryDescriptor(unsigned long long *offset) {
    if (offset) *offset = 0;
    return nullptr;
}
void *XeGraphics::newResource() { return XE_ALLOW_LIVE_HW_START ? new XeAccelResource : nullptr; }
// 25G342 0x26f8d and 0x527fc. Resource::prepare publishes the leaves
// before the superclass commits. Reject any map/VA other than that pair.
class XeMemoryMap final : public IOAccelMemoryMap {
    OSDeclareDefaultStructors(XeMemoryMap)
public:
    XeGraphics *graphics = nullptr;
    bool commitIntoGPUPageTable();
    bool releaseFromGPUPageTable();
    bool updateGPUPageTable();
};
OSDefineMetaClassAndStructors(XeMemoryMap, IOAccelMemoryMap)
bool XeMemoryMap::commitIntoGPUPageTable() {
    if (!XE_ALLOW_LIVE_HW_START || !graphics) return false;
    bool kernel=queueField<IOAccelTask *>(this,0x90)==queueField<IOAccelTask *>(graphics,0x150);
    bool ok=graphics->changeMapping(this,false);
    if (kernel) XE_FIRST("XeGFX: commitIntoGPUPageTable task=kernel ok=%u\n",unsigned(ok));
    else XE_FIRST("XeGFX: commitIntoGPUPageTable task=user ok=%u\n",unsigned(ok));
    return ok;
}
bool XeMemoryMap::updateGPUPageTable() { return commitIntoGPUPageTable(); }
bool XeMemoryMap::releaseFromGPUPageTable() {
    // Resource::complete owns unmap. A queued GPU reference defers it to IRQ.
    return XE_ALLOW_LIVE_HW_START && graphics && graphics->changeMapping(this,true);
}
void *XeGraphics::newMemoryMap() {
    if (!XE_ALLOW_LIVE_HW_START) return nullptr;
    auto map = new XeMemoryMap;
    if (map) map->graphics = this;
    return map;
}
static_assert(sizeof(XeGraphics) == sizeof(IOGraphicsAccelerator2) + sizeof(xe::Device) + sizeof(xe::GraphicsDiag) + sizeof(Family) + 24);
OSDefineMetaClassAndStructors(XeGraphics, IOGraphicsAccelerator2)
extern "C" {
// Module loading is independent of the IOService hardware start guard.
static kern_return_t kmodStart(kmod_info_t *, void *) { return KERN_SUCCESS; }
static kern_return_t kmodStop(kmod_info_t *, void *) { return KERN_SUCCESS; }
KMOD_EXPLICIT_DECL(org.hacktion.XeGraphics, "0.1.0", kmodStart, kmodStop)
}
