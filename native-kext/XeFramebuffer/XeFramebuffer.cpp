// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "Gate.hpp"
#include "../XeGraphics/core/Breadcrumb.hpp"
#include <kern/thread.h>
#include "core/FbCounters.hpp"
#include "hw/VBlank.hpp"
#include "hw/Modeset.hpp"
#include "hw/AuxBacklight.hpp"
#include <libkern/c++/OSArray.h>
#include "../XeGraphics/hw/Diag.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "core/Stream.hpp"
#include <IOKit/IOLocks.h>
#include <IOKit/IONotifier.h>
#include "../XeGraphics/hw/DisplayLink.hpp"
#include <kern/clock.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <mach/kmod.h>

class XeFBClientControl final : public AppleGraphicsDeviceControl {
    OSDeclareDefaultStructors(XeFBClientControl)
    xe::Control state;
public:
    void link(unsigned bits) { state.setLink(bits); }
    void timing(unsigned id) { state.setTiming(id); }
    void connected(bool value) { state.setConnected(value); }
    bool start(IOService *p) override;
    void stop(IOService *p) override { state.setOnline(false); if (XE_ALLOW_LIVE_HW_START) AppleGraphicsDeviceControl::stop(p); }
    IOReturn vendor_doDeviceAttribute(unsigned int, unsigned long *, unsigned long,
                                      unsigned long *, unsigned long *, IOExternalMethodArguments *);
};
static_assert(sizeof(XeFBClientControl) == 0x118);
OSDefineMetaClassAndStructors(XeFBClientControl, AppleGraphicsDeviceControl)

class XeFramebuffer final : public IOFramebuffer {
    OSDeclareDefaultStructors(XeFramebuffer)
    xe::Bar0 bar;
    xe::FrameDiag diag{};
    xe::Modeset modes{};
    xe::Stream stream{};
    void publishBrightness(unsigned level) {
        auto params=OSDictionary::withCapacity(1);
        auto brightness=OSDictionary::withCapacity(3);
        if (params && brightness) {
            auto add=[&](const char *key,unsigned value) {
                auto n=OSNumber::withNumber(value,32);
                bool ok=n && brightness->setObject(key,n);
                if (n) n->release();
                return ok;
            };
            if (add(kIODisplayMinValueKey,0) && add(kIODisplayMaxValueKey,1024) &&
                add(kIODisplayValueKey,level) &&
                params->setObject(kIODisplayBrightnessKey,brightness))
                setProperty(kIODisplayParametersKey,params);
        }
        if (brightness) brightness->release();
        if (params) params->release();
    }
    bool adjust(unsigned value) {
        if (diag.brightness==~0u || value>1024 || !pipe->activity()) return false;
        xe::AuxBacklight aux(registers);
        if (aux.slider(value,true)!=xe::AuxBacklight::Ok) return false;
        diag.brightness=value;
        return true;
    }
    xe::PCIState initial{};
    bool ready=false;
    using D=xe::Diagnostic;
    void report() {
        xe::FrameSnapshot snapshot{diag,modes.boot};
        if (pipe) {
            snapshot.displayQueued=pipe->displayQueued;
            snapshot.displayRetired=pipe->displayRetired;
            snapshot.linearRetired=pipe->linearRetired;
            snapshot.drains=pipe->drains;
            snapshot.cancelled=pipe->cancelled;
            snapshot.firstFrames=pipe->firstFrames;
            snapshot.pending=!pipe->idle() || complete;
            snapshot.commits=pipe->power.commits;
            snapshot.failures=pipe->power.failures;
            snapshot.rollbacks=pipe->power.rollbacks;
            snapshot.timeouts=pipe->status().exitTimeouts;
            snapshot.blocks=pipe->status().compressionBlocks;
            snapshot.requested=pipe->status().psrRequested();
        }
        D::publish(snapshot,this,getProvider());
    }
    using Interrupts=xe::DisplayInterrupts<OSObject>;
    Interrupts interrupts;
    IORecursiveLock *lock = nullptr;
    struct Guard {
        IORecursiveLock *gate;
        explicit Guard(IORecursiveLock *l) : gate(l) { IORecursiveLockLock(l); }
        void lock() { IORecursiveLockLock(gate); }
        void unlock() { IORecursiveLockUnlock(gate); }
        void *thread() { return current_thread(); }
        void sleep(void *event) { IORecursiveLockSleep(gate,event,THREAD_UNINT); }
        void wake(void *event) { IORecursiveLockWakeup(gate,event,false); }
        ~Guard() { unlock(); }
    };
    xe::VBlank source;
    xe::XeMMIO registers{};
    xe::Transaction *pipe = nullptr;
    XeFBClientControl *control = nullptr;
    IONotifier *surfaceMatch=nullptr;
    using Completion = Family::Completion;
    Completion complete = nullptr;
    OSObject *completionContext = nullptr;
    xe::CallbackFlight completing;
    uint64_t completedFence=0;
    bool completed=false, stopping=false, publishingBrightness=false;
    void finish(Guard &guard,bool display=false,bool pipeVBL=false) {
        if (!completed || !complete) return;
        auto callback=complete;
        auto ctx=completionContext;
        auto fence=completedFence;
        complete=nullptr;
        completionContext=nullptr;
        completed=false;
        completing.run(guard,[&] {
            callback(ctx,fence,display,pipeVBL);
            ctx->release();
        });
    }
    void closeCallbacks(Guard &guard) {
        stopping=true;
        interrupts.close(guard);
        completing.drain(guard);
    }
    using Mode = xe::PanelMode;
    using Scanout = xe::Scanout;
    void record(Scanout mode) {
        if (control) control->timing(mode.id);
        diag.mode=mode.id;
        diag.depth=mode.depth;
        diag.format=mode.format();
        diag.refresh=mode.hz();
        if (pipe) pipe->setRefresh(diag.refresh);
        diag.bpc=mode.bits();
    }
    bool latched(Scanout mode) const {
        xe::GOP g{};
        return xe::GOP::probe(xe::DisplayRead::from(registers),g) && g.native(mode);
    }
    void unwind() {
        Guard guard(lock);
        closeCallbacks(guard);
        if (pipe) pipe->activity();
        if (complete) { recordCompletion(0); finish(guard); }
        source = {};
        registers = {};
        complete = nullptr;
        completionContext = nullptr;
        if (control) control->release();
        control = nullptr;
        delete pipe;
        pipe = nullptr;
        bar.detach();
    }
public:
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || pipe) return false;
        IOLog("XeFB: start\n");
        stopping=false;
        diag={};
        modes={};
        stream={};
        removeProperty(kIODisplayParametersKey);
        removeProperty("IODisplayEDID");
        report();
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        auto pci=OSDynamicCast(IOPCIDevice,p);
        uint16_t changed=0;
        auto failed=[&]() {
            bar.detach();
            if (changed&2) pci->setMemoryEnable(false);
            diag.fail();
            IOLog("XeFB: failed step=%u reject=%u\n",diag.step,unsigned(diag.gopReject));
            report();
            return false;
        };
#if XE_ALLOW_LIVE_HW_START
        if (!xe::fbCounters.publish(this, xe::FbCounters::names)) return failed();
#endif
        if (!lock) lock = IORecursiveLockAlloc();
        if (!lock || !pci || !xe::Bar0::matches(p) ||
            !xe::identifyDisplay(this,p->getRegistryEntryID())) return failed();
        diag.mark(D::PCI);
        xe::XeMMIO io{};
        if (!xe::prepareDisplay(pci,initial,changed,bar,io,[](unsigned ms){ IOSleep(ms); }))
            return failed();
        auto aperture=pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
#pragma clang diagnostic pop
        if (!aperture || !xe::validRange(aperture->getPhysicalAddress(),aperture->getLength(),true))
            return failed();
        diag.mark(D::GOPProbe);
        report();
        auto &gop=modes.boot;
        diag.gopReject=backing(aperture).adopt(io,gop,diag.firstPte,[&](bool checkingPages) {
            if (checkingPages) diag.mark(D::GGTT);
            report();
        });
        if (diag.gopReject!=xe::GOPMemory::Reject::None) return failed();
        modes.bootColor=io.read(xe::Modeset::color);
        if (modes.bootColor==~0u) return failed();
        IOLog("XeFB: GOP=0x%x AUX\n",gop.surface);
        uint8_t blocks[256];
        xe::AuxBacklight aux(io);
        xe::PanelEDID parsed;
        if (aux.edid(blocks)==xe::AuxBacklight::Ok && blocks[126]==1 &&
            aux.edid(blocks+128,1)==xe::AuxBacklight::Ok && parsed.parse(blocks,sizeof(blocks)))
            setProperty("IODisplayEDID",blocks,sizeof(blocks));
        // IOFramebuffer::extGetAttribute(gsl*) reads these OSNumbers.
        // Initialize the same 16.16 unity as its connection parameters.
        const char *scales[]={"IOFBRedGammaScale","IOFBGreenGammaScale","IOFBBlueGammaScale"};
        for (auto key:scales)
            if (!getProperty(key)) setProperty(key,0x10000u,32);
        record({1,unsigned(gop.native())});
        diag.active=true;
        diag.mark(D::FamilyStart);
        report();
        registers = io;
        unsigned level=0;
        if (xe::AuxBacklight(io).slider(level,false)==xe::AuxBacklight::Ok) {
            diag.brightness=level;
            publishBrightness(level);
            setProperty(kIODisplayHasBacklightKey,true);
        } else removeProperty(kIODisplayHasBacklightKey);
        pipe = new xe::Transaction(io, this, [](void *ctx, uint64_t fence) {
            static_cast<XeFramebuffer *>(ctx)->recordCompletion(fence);
        },gop.link());
        auto edid=panelData();
        diag.edidBlocks=edid ? edid->getLength()/128 : 0;
        if (edid) edid->release();
        IOLog("XeFB: bklt=0x%x EDID=%u family\n",diag.brightness,diag.edidBlocks);
        control = new XeFBClientControl;
        if (pipe && control && control->init() && IOFramebuffer::start(p)) {
            control->link(gop.link());
            control->timing(diag.mode);
            if (control->attach(this)) {
                if (control->start(this)) {
                    // Both personalities match the same PCI nub. Never block its
                    // matching thread waiting for a sibling in another category.
                    {
                        Guard guard(lock);
                        ready=true;
                        diag.mark(D::Online);
                        report();
                    }
                    // Family2 0x3af50 waits indefinitely for IOSurfaceRoot.
                    // Let IOKit sequence both dependencies without parking
                    // this nub's matching thread or holding our lock.
                    auto match=IOService::nameMatching("IOSurfaceRoot");
                    if (match) {
                        surfaceMatch=IOService::addMatchingNotification(gIOFirstMatchNotification,match,
                            [](void *target,void *,IOService *root,IONotifier *) {
                                return xe::DisplayMatch::surface(static_cast<IOService *>(target),root,
                                                                 kIOServiceAsynchronous);
                            },p);
                        match->release();
                    }
                    if (surfaceMatch) {
                        IOLog("XeFB: online\n");
                        return true;
                    }
                    {
                        Guard guard(lock);
                        ready=false;
                        diag.mark(D::FamilyStart);
                    }
                    control->stop(this);
                }
                control->detach(this);
            }
            IOFramebuffer::stop(p);
        }
        unwind();
        return failed();
    }
    void stop(IOService *p) override {
        if (!pipe) return;
        xe::DisplayMatch::stop(p,surfaceMatch);
        {
            Guard guard(lock);
            ready=false;
            closeCallbacks(guard);
            diag.mark(D::Stop);
            diag.bound=diag.vbl=false;
            report();
        }
        control->stop(this);
        control->detach(this);
        IOFramebuffer::stop(p);
        unwind();
    }
    void free() override {
        if (lock) IORecursiveLockFree(lock);
        IOFramebuffer::free();
    }
    IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc fn, OSObject *target,
                                      void *ref, void **id) override {
        if (type != kIOFBVBLInterruptType && type != kIOFBConnectInterruptType) return kIOReturnUnsupported;
        if (!fn || !id) return kIOReturnBadArgument;
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe || stopping) return kIOReturnNotReady;
        bool connection=type==kIOFBConnectInterruptType;
        auto channel=connection ? Interrupts::Connect :
                     target==this ? Interrupts::Frame : Interrupts::Pipe;
        auto token=interrupts.install(channel,fn,target,ref);
        if (!token) return kIOReturnBusy;
        if (channel==Interrupts::Frame) XE_FIRST("XeFB: VBL register\n");
        if (channel==Interrupts::Pipe) XE_FIRST("XeFB: pipe VBL register\n");
        *id = reinterpret_cast<void *>(token);
        return kIOReturnSuccess;
    }
    IOReturn unregisterInterrupt(void *id) override {
        XE_FIRST("XeFB: unregisterInterrupt\n");
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        return interrupts.remove(guard,uintptr_t(id)) ? kIOReturnSuccess : kIOReturnBadArgument;
    }
    IOReturn setInterruptState(void *id, UInt32 state) override {
        XE_FIRST("XeFB: setInterruptState state=%u\n",state);
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!interrupts.enable(uintptr_t(id),state!=0)) return kIOReturnBadArgument;
        if ((uintptr_t(id)&3)==Interrupts::Pipe && state) XE_FIRST("XeFB: pipe VBL enabled\n");
        return kIOReturnSuccess;
    }
    // IOFramebuffer queues power work once open. Before open there is no
    // controller to acknowledge it (IntelXeFB.cpp powerApply).
    IOReturn setPowerState(unsigned long ordinal, IOService *device) override {
        XE_FIRST("XeFB: power %lu\n",ordinal);
        if (!XE_ALLOW_LIVE_HW_START || !lock || ordinal>2) return kIOReturnNotReady;
        if (opened) return IOFramebuffer::setPowerState(ordinal,device);
        return setAttribute(kIOPowerAttribute,ordinal);
    }
    using IOFramebuffer::newUserClient;
    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **client) override {
        if (!type) XE_FIRST("XeFB: newUserClient type=0\n");
        auto result=IOFramebuffer::newUserClient(task,security,type,client);
        if (!type) {
            XE_FIRST("XeFB: newUserClient type=0 returned result=0x%x\n",result);
            // A later duplicate open must not erase the first successful handoff.
            if (!result && client && *client) setProperty("XeFBServerOpened",true);
        }
        return result;
    }
    IOReturn setAttribute(IOSelect attr, uintptr_t value) override {
        XE_FIRST("XeFB: setAttribute attr=0x%x\n",attr);
        if (attr=='bklt') {
            XE_FIRST("XeFB: bklt set value=%lu\n",static_cast<unsigned long>(value));
            if (value>1024) return kIOReturnBadArgument;
            if (!lock) return kIOReturnNotReady;
            Guard guard(lock);
            if (stopping || !ready || !pipe || !diag.active || !pipe->power.running()) return kIOReturnNotReady;
            if (!adjust(unsigned(value))) return kIOReturnIOError;
            XE_FIRST("XeFB: bklt AUX returned\n");
            report();
            // Serialize AUX under the panel lock. One publisher snapshots
            // the newest value after concurrent or reentrant registry calls.
            if (publishingBrightness) return kIOReturnSuccess;
            publishingBrightness=true;
            do {
                value=diag.brightness;
                guard.unlock();
                publishBrightness(unsigned(value));
                guard.lock();
            } while (!stopping && ready && value!=diag.brightness);
            publishingBrightness=false;
            XE_FIRST("XeFB: bklt published\n");
            return kIOReturnSuccess;
        }
        if (attr!=kIOPowerAttribute && attr!=kIODriverPowerAttribute)
            return IOFramebuffer::setAttribute(attr,value);
        XE_FIRST("XeFB: power attribute=%lu\n",static_cast<unsigned long>(value));
        if (!XE_ALLOW_LIVE_HW_START || !lock || value>2) return kIOReturnBadArgument;
        Guard guard(lock);
        if (!pipe) return kIOReturnNotReady;
        using Power=xe::DisplayPower;
        auto from=pipe->power.current();
        // The PCI owner trains into Blank after D0 and enables IRQ before On.
        // An independently delivered IOFB wake must not access sleeping BARs.
        if (diag.bound && !diag.vbl && value!=Power::Sleep) {
            if (value==Power::On) return kIOReturnNotReady;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            auto pci=OSDynamicCast(IOPCIDevice,getProvider());
            uint8_t cap=0;
            if (!pci || !pci->findPCICapability(1,&cap) || cap<0x40 || cap>0xf8 || (cap&3) ||
                (pci->configRead16(cap+4)&3)) return kIOReturnNotReady;
            auto command=pci->configRead16(4);
            if (command==0xffff || (command&6)!=6) return kIOReturnNotReady;
#pragma clang diagnostic pop
        }
        bool ok=pipe->power.setPowerState(unsigned(value),{this,[](void *p,Power::Step step,xe::PowerImage &image) {
            auto fb=static_cast<XeFramebuffer *>(p);
            if (step==Power::ExitPSR) return fb->pipe->activity();
            if (step==Power::StopFlips) {
                if (!fb->pipe->drain([&](unsigned displayed,unsigned armed) {
                    return fb->bootPresent() &&
                        fb->modes.handBack(fb->registers,displayed,armed,[] { IOSleep(1); });
                })) return false;
                fb->diag.tileBase=0;
                return !fb->complete || fb->completed;
            }
            if (step==Power::Restore) return fb->pipe->activity() && fb->pipe->power.restore(fb->registers);
            if (fb->opened) {
                if (step==Power::Dark) fb->handleEvent(kIOFBNotifyWillPowerOff);
                if (step==Power::Down) fb->handleEvent(kIOFBNotifyWillSleep,reinterpret_cast<void *>(1));
                if (step==Power::FreshLatch) fb->handleEvent(kIOFBNotifyWillPowerOn);
            }
            auto provider=fb->getProvider();
            if (!provider || provider->callPlatformFunction("XePanelStep7D55V1",false,fb,&step,&image,nullptr)
                                !=kIOReturnSuccess) return false;
            if (step==Power::FreshLatch) {
                Scanout target{fb->diag.mode,fb->diag.depth};
                if (!fb->latched(target) && fb->modes.change(fb->registers,fb->modes.startup(),
                    target,[] { IOSleep(1); })!=xe::Modeset::Applied) return false;
                if (fb->modes.matches(fb->registers,target)) {
                    fb->pipe->releaseScanout();
                    fb->diag.tileBase=0;
                }
                if (fb->diag.brightness!=~0u && !fb->adjust(fb->diag.brightness)) return false;
            }
            if (fb->opened && step==Power::Dark) fb->handleEvent(kIOFBNotifyDidPowerOff);
            return true;
        }});
        if (ok && from==Power::Sleep && value!=Power::Sleep) {
            source.rebase();
            pipe->awaitingFrame=true;
            if (opened) handleEvent(kIOFBNotifyDidWake,reinterpret_cast<void *>(1));
        }
        if (ok && opened && value==Power::On && from!=Power::On) handleEvent(kIOFBNotifyDidPowerOn);
        diag.mark(value==Power::Sleep ? D::Sleep:D::Resume);
        if (!ok) diag.fail();
        else diag.active=value==Power::On;
        if (!ok || !diag.active) { stream={}; diag.streamConfigured=false; }
        if (control) control->connected(ok && diag.active);
        report();
        finish(guard);
        return ok ? kIOReturnSuccess : kIOReturnNotReady;
    }
    OSData *panelData() {
        auto provider=getProvider();
        if (!XE_ALLOW_LIVE_HW_START || !provider) return nullptr;
        auto property=copyProperty("IODisplayEDID");
        if (!property) property=provider->copyProperty("IODisplayEDID");
        auto data=OSDynamicCast(OSData,property);
        if (property && !data) property->release();
        xe::PanelEDID mode;
        if (data && !mode.parse(static_cast<const uint8_t *>(data->getBytesNoCopy()),data->getLength())) {
            data->release();
            return nullptr;
        }
        return data;
    }
    xe::Control::Result streamQuery(unsigned selector,const void *input,unsigned long bytes,
                                    void *out,unsigned long *size) {
        if (!lock) return xe::Control::Offline;
        Guard guard(lock);
        if (!ready || !pipe || !pipe->power.running() || !diag.active || !control ||
            !latched({diag.mode,diag.depth})) return xe::Control::Offline;
        auto result=stream.query(selector,input,bytes,out,size,[&](unsigned block,uint8_t *data) {
            IOByteCount length=128;
            return getDDCBlock(0,block+1,kIODDCBlockTypeEDID,0,data,&length)==kIOReturnSuccess;
        });
        diag.streamConfigured=stream.configured;
        diag.lastSelector=selector;
        diag.streamResult=result;
        report();
        return result;
    }
    bool hasDDCConnect(IOIndex index) override {
        if (index) return false;
        auto data=panelData();
        if (!data) return false;
        data->release();
        return true;
    }
    IOReturn getDDCBlock(IOIndex index, UInt32 block, IOSelect type, IOOptionBits,
                         UInt8 *dst, IOByteCount *length) override {
        if (index || !block || type!=kIODDCBlockTypeEDID || !dst || !length || *length<128)
            return kIOReturnBadArgument;
        auto data=panelData();
        if (!data) return kIOReturnNotReady;
        bool ok=block<=data->getLength()/128;
        if (ok) {
            __builtin_memcpy(dst,static_cast<const uint8_t *>(data->getBytesNoCopy())+128*(block-1),128);
            *length=128;
        }
        data->release();
        return ok ? kIOReturnSuccess : kIOReturnBadArgument;
    }
    IOReturn setDetailedTimings(OSArray *array) override {
        // Only aliases of the permanent immutable EDO142 modes are accepted.
        if (!array) return kIOReturnSuccess;
        if (array->getCount()>getDisplayModeCount()) return kIOReturnUnsupportedMode;
        for (unsigned i=0;i<array->getCount();++i) {
            auto data=OSDynamicCast(OSData,array->getObject(i));
            if (!data || data->getLength()!=sizeof(IODetailedTimingInformationV2))
                return kIOReturnBadArgument;
            bool found=false;
            for (unsigned id=1;id<=getDisplayModeCount();++id) {
                IODetailedTimingInformationV2 t{};
                Scanout{id,0}.timing(t);
                if (!memcmp(&t,data->getBytesNoCopy(),sizeof(t))) found=true;
            }
            if (!found) return kIOReturnUnsupportedMode;
        }
        return kIOReturnSuccess;
    }
    IOReturn setDisplayMode(IODisplayModeID id, IOIndex depth) override {
        XE_FIRST("XeFB: setDisplayMode id=%u depth=%u\n",unsigned(id),unsigned(depth));
        Scanout next{unsigned(id),unsigned(depth)};
        if (!next.valid()) return kIOReturnUnsupportedMode;
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe || !diag.active || !pipe->power.running()) return kIOReturnNotReady;
        if (!supports(next)) return kIOReturnUnsupportedMode;
        if (!pipe->idle() || complete) return kIOReturnBusy;
        using M=xe::Modeset;
        auto start=nowNS();
        unsigned pinned=pipe->scanout();
        bool same=diag.mode==next.id && diag.depth==next.depth;
        auto result=same && modes.matches(registers,next,pinned,pipe->linear()) ? M::Unchanged :
            pipe->activity() && bootPresent() ?
            modes.change(registers,{diag.mode,diag.depth},next,[] { IOSleep(1); },pinned) : M::Unsafe;
        diag.elapsed=nowNS()-start;
        bool ok=result==M::Applied || result==M::Unchanged;
        diag.error=ok ? 0 : unsigned(result);
        if (result==M::Applied || result==M::Readback || result==M::Late || result==M::Lost) {
            stream={};
            diag.streamConfigured=false;
            if (result!=M::Lost && (result!=M::Applied || !next.depth)) pipe->releaseScanout();
            diag.tileBase=pipe->scanout();
        }
        if (result==M::Applied) ++diag.changes;
        if (ok) record(next);
        if (ok || result==M::Readback || result==M::Late) control->connected(true);
        if (result==M::Readback || result==M::Late) record(modes.startup());
        if (result==M::Lost) {
            diag.active=false;
            diag.mode=diag.refresh=diag.bpc=diag.format=diag.depth=0;
            control->connected(false);
        }
        report();
        return ok ? kIOReturnSuccess : result==M::Timeout ? kIOReturnTimeout : kIOReturnNotReady;
    }
    xe::Transaction *transactions() const { return pipe; }
    // Serialized by the display owner with producer and IRQ callbacks.
    bool submitTransaction(xe::Flip, Family::Transfer &, Completion, OSObject *);
    bool connectDisplay(Family &);
    using IOFramebuffer::callPlatformFunction;
    IOReturn callPlatformFunction(const char *name, bool wait, void *a, void *b, void *c, void *d) override {
        if (!name || strcmp(name, "XeConnectDisplayV4"))
            return IOService::callPlatformFunction(name, wait, a, b, c, d);
        if (!XE_ALLOW_LIVE_HW_START || !a || !b || !c || !d || !lock) return kIOReturnBadArgument;
        auto gpu = static_cast<IOService *>(a);
        Guard guard(lock);
        if (!gpu->metaCast("XeGraphics") || gpu->getProvider() != getProvider() ||
            isInactive() || !ready || !pipe) return kIOReturnNotReady;
        xe::GOP shared{}, local{};
        if (!xe::GOP::probe(*static_cast<const xe::DisplayRead *>(d),shared) ||
            !xe::GOP::probe(xe::DisplayRead::from(registers),local) ||
            !shared.startup() || shared.surface!=modes.boot.surface || shared.link()!=modes.boot.link() ||
            !shared.sameScanout(local) || !bootPresent() ||
            !connectDisplay(*static_cast<Family *>(b))) return kIOReturnNotReady;
        setProperty("XeGOPProbeV1",&shared,sizeof(shared));
        *static_cast<DisplayLink *>(c) = {this,
            [](IOFramebuffer *fb, xe::DisplayEdges edges) {
                static_cast<XeFramebuffer *>(fb)->displayIRQ(edges, nowNS(), false);
            },
            [](IOFramebuffer *fb, uint64_t token) {
                static_cast<XeFramebuffer *>(fb)->produced(token, nowNS());
            },initial.before,uint32_t(diag.firstPte&xe::GOPMemory::mask),[](IOFramebuffer *fb,bool bound,bool vbl) {
                auto target=static_cast<XeFramebuffer *>(fb);
                Guard guard(target->lock);
                if (!target->ready) return;
                target->diag.bound=bound;
                target->diag.vbl=vbl;
                target->report();
            }};
        return kIOReturnSuccess;
    }
    static uint64_t nowNS() {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns;
    }
    bool requestIdle(const xe::IdleWindow &);
    bool cursorReady() {
        if (!lock) return false;
        Guard guard(lock);
        return !stopping && ready && pipe && pipe->power.running() && pipe->activity();
    }
    IOReturn setCursorImage(void *image) override {
        XE_FIRST("XeFB: setCursorImage\n");
        if (!cursorReady()) return kIOReturnNotReady;
        return IOFramebuffer::setCursorImage(image);
    }
    IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override {
        XE_FIRST("XeFB: setCursorState\n");
        if (!cursorReady()) return kIOReturnNotReady;
        return IOFramebuffer::setCursorState(x,y,visible);
    }
    bool produced(uint64_t fence, uint64_t ns);
    xe::Panel::Result displayIRQ(xe::DisplayEdges edges, uint64_t ns, bool expired);
    // Transaction::vblank and drain call this synchronously under lock.
    // Publish only after the surrounding state change has completed.
    void recordCompletion(uint64_t fence) {
        completed=complete!=nullptr;
        completedFence=fence;
    }
    IODeviceMemory *apertureMemory() {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        auto pci=OSDynamicCast(IOPCIDevice,getProvider());
        auto mem=pci ? pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2) : nullptr;
#pragma clang diagnostic pop
        return mem && xe::validRange(mem->getPhysicalAddress(),mem->getLength(),true) ? mem : nullptr;
    }
    xe::GOPMemory backing(IODeviceMemory *mem) const {
        return {bar.gsm(),mem->getPhysicalAddress(),mem->getLength()};
    }
    bool bootPresent() {
        auto mem=apertureMemory();
        return mem && backing(mem).present(modes.boot,diag.firstPte,registers);
    }
    IODeviceMemory *getApertureRange(IOPixelAperture aperture) override {
        XE_FIRST("XeFB: getApertureRange aperture=%u\n",unsigned(aperture));
        if (!XE_ALLOW_LIVE_HW_START || aperture != kIOFBSystemAperture || !lock) return nullptr;
        Guard guard(lock);
        auto mem=pipe ? apertureMemory() : nullptr;
        return mem ? backing(mem).range(mem,registers,modes.boot,diag.firstPte,diag.mode) : nullptr;
    }
    IOItemCount getConnectionCount() override { return 1; }
    IOReturn setAttributeForConnection(IOIndex index,IOSelect attr,uintptr_t value) override {
        XE_FIRST("XeFB: setAttributeForConnection attr=0x%x\n",attr);
        if (index) return kIOReturnBadArgument;
        if (attr=='bklt') return setAttribute(attr,value);
        // AppleBacklight commits each slider step synchronously via bklt.
        if (attr==kConnectionFlushParameters && lock) {
            Guard guard(lock);
            if (pipe && diag.brightness!=~0u && pipe->power.running()) return kIOReturnSuccess;
        }
        return IOFramebuffer::setAttributeForConnection(index,attr,value);
    }
    IOReturn getAttributeForConnection(IOIndex index,IOSelect attr,uintptr_t *value) override {
        XE_FIRST("XeFB: getAttributeForConnection attr=0x%x\n",attr);
        if (index || !value) return kIOReturnBadArgument;
        if (attr=='bklt') {
            XE_FIRST("XeFB: bklt get\n");
            return getAttribute(attr,value);
        }
        if (attr==kConnectionFlags) { *value=kIOConnectionBuiltIn; return kIOReturnSuccess; }
        if (attr==kConnectionEnable || attr==kConnectionCheckEnable ||
            attr==kConnectionControllerColorDepth || attr==kConnectionColorDepthsSupported) {
            if (!lock) return kIOReturnNotReady;
            Guard guard(lock);
            if (!pipe) return kIOReturnNotReady;
            if (attr==kConnectionControllerColorDepth)
                *value=modes.boot.link()==8 ? kIODisplayRGBColorComponentBits8 : kIODisplayRGBColorComponentBits10;
            else if (attr==kConnectionColorDepthsSupported)
                *value=kIODisplayRGBColorComponentBits8 |
                    (modes.boot.link()==8 ? 0 : kIODisplayRGBColorComponentBits10);
            else *value=diag.active;
            return kIOReturnSuccess;
        }
        return IOFramebuffer::getAttributeForConnection(index,attr,value);
    }
    IOReturn enableController() override {
        XE_FIRST("XeFB: enableController\n");
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        return pipe && latched({diag.mode,diag.depth}) ? kIOReturnSuccess : kIOReturnNotReady;
    }
    IOReturn getAttribute(IOSelect attr, uintptr_t *value) override {
        XE_FIRST("XeFB: getAttribute attr=0x%x\n",attr);
        if (!value) return kIOReturnBadArgument;
        if (attr=='bklt') {
            if (!lock) return kIOReturnNotReady;
            Guard guard(lock);
            if (!pipe || diag.brightness==~0u) return kIOReturnNotReady;
            *value=diag.brightness;
            return kIOReturnSuccess;
        }
        if (attr!=kIOPowerAttribute && attr!=kIODriverPowerAttribute)
            return IOFramebuffer::getAttribute(attr,value);
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe) return kIOReturnNotReady;
        *value=pipe->power.current();
        return kIOReturnSuccess;
    }
    IOReturn setGammaTable(UInt32 channels, UInt32 count, UInt32 bits, void *data) override {
        if (!data || channels!=3 || count!=1024 || (bits!=16 && bits!=10)) return kIOReturnBadArgument;
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe || !pipe->idle() || pipe->power.current()!=xe::DisplayPower::Blank)
            return kIOReturnNotReady;
        return pipe->power.updateGamma(data,count,bits) ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    const char *getPixelFormats() override { return Scanout::formats; }
    bool supports(Scanout mode) const {
        return mode.valid() && (modes.boot.link()!=8 || (mode.id==1 && !mode.depth));
    }
    IOItemCount getDisplayModeCount() override { return modes.boot.link()==8 ? 1 : Scanout::count; }
    IOReturn getDisplayModes(IODisplayModeID *out) override {
        if (!out) return kIOReturnBadArgument;
        for (unsigned i=0;i<getDisplayModeCount();++i) out[i]=IODisplayModeID(i+1);
        return kIOReturnSuccess;
    }
    IOReturn getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *out) override {
        Scanout mode{unsigned(id),0};
        if (!out || !supports(mode)) return kIOReturnBadArgument;
        *out={};
        out->flags=kDisplayModeValidFlag | (id==1 ? kDisplayModeDefaultFlag|kDisplayModeSafeFlag : 0);
        out->nominalWidth=Mode::width;
        out->nominalHeight=Mode::height;
        out->imageWidth=300;
        out->imageHeight=200;
        out->maxDepthIndex=modes.boot.link()==8 ? 0 : 1;
        out->refreshRate=mode.hz()<<16;
        return kIOReturnSuccess;
    }
    IOReturn getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *out) override {
        Scanout mode{unsigned(id),0};
        if (!out || !supports(mode)) return kIOReturnBadArgument;
        *out={};
        out->appleTimingID=kIOTimingIDInvalid;
        out->flags=kIODetailedTimingValid;
        mode.timing(out->detailedInfo.v2);
        return kIOReturnSuccess;
    }
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID id, IOIndex depth) override {
        return supports({unsigned(id),unsigned(depth)}) ? 1ull<<depth : 0;
    }
    IOReturn getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture aperture,
                                 IOPixelInformation *out) override {
        Scanout mode{unsigned(id),unsigned(depth)};
        if (!out || !supports(mode) || aperture!=kIOFBSystemAperture) return kIOReturnBadArgument;
        *out={};
        out->activeWidth=Mode::width;
        out->activeHeight=Mode::height;
        out->bytesPerRow=Mode{}.pitch;
        out->bytesPerPlane=out->bytesPerRow*Mode::height;
        out->pixelType=kIORGBDirectPixels;
        out->bitsPerPixel=32;
        out->componentCount=3;
        out->bitsPerComponent=mode.bits();
        for (unsigned i=0;i<3;++i) out->componentMasks[i]=mode.mask(i);
        __builtin_memcpy(out->pixelFormat,Scanout::formats+33*depth,33);
        return kIOReturnSuccess;
    }
    IOReturn getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth) override {
        if (!id || !depth) return kIOReturnBadArgument;
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe) return kIOReturnNotReady;
        *id=1;
        *depth=IOIndex(modes.startup().depth);
        return kIOReturnSuccess;
    }
    IOReturn getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth) override {
        if (!id || !depth) return kIOReturnBadArgument;
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe || !diag.mode) return kIOReturnNotReady;
        *id=IODisplayModeID(diag.mode);
        *depth=IOIndex(diag.depth);
        return kIOReturnSuccess;
    }
};
static_assert(sizeof(IOFramebuffer) == 0x1d0);
static_assert(sizeof(XeFramebuffer) == 0x3b0);
OSDefineMetaClassAndStructors(XeFramebuffer, IOFramebuffer)

bool XeFramebuffer::submitTransaction(xe::Flip f, Family::Transfer &transfer,
                                      Completion callback, OSObject *ctx) {
    Guard held(lock);
    completing.drain(held); // Family2 can run the next head before done returns.
    if (stopping || !diag.active || !pipe || !pipe->power.running() || !callback || !ctx ||
        complete || completing.busy() || !pipe->idle()) return false;
    // Only Family2 framebuffer allocations follow the boot BGRA8 mode.
    // The cross-process Tile4 import contract is exclusively RGB10A2.
    if (f.display) {
        if (f.fence || f.guard || f.dpt || transfer.acquire ||
            (f.ggtt && (diag.depth || diag.mode!=1 || modes.boot.link()!=8)) ||
            !pipe->submitDisplay(f.ggtt)) return false;
    } else if (diag.depth!=1 && (modes.boot.link()!=8 || diag.mode!=1 || transfer.acquire || !f.dpt))
        return false;
    else if (transfer.acquire) {
        auto pool=transfer.acquire(transfer.provider);
        auto &o=transfer.offer;
        if (!pool || !pipe->importSurface(*pool,o.key,o.layout,transfer.pages,f.fence,f.guard)) return false;
    } else if (!pipe->submitTransaction(f.fence,f.ggtt,f.guard,f.dpt)) return false;
    ctx->retain();
    complete = callback;
    completionContext = ctx;
    return true;
}
// The display owner binds these callbacks before prepareBoot, and drains
// producer/IRQ callbacks before destruction. No cross-kext vtable casts.
bool XeFramebuffer::connectDisplay(Family &ops) {
    if (!XE_ALLOW_LIVE_HW_START || !pipe) return false;
    ops.submit = [](void *, IOFramebuffer *fb, xe::Flip f, Family::Transfer &transfer, OSObject *p, Completion done) {
        auto target = OSDynamicCast(XeFramebuffer, fb);
        return target && target->submitTransaction(f,transfer,done,p);
    };
    ops.cancel = [](void *, IOFramebuffer *fb, OSObject *p) {
        auto target = OSDynamicCast(XeFramebuffer, fb);
        if (!target || !target->lock) return;
        OSObject *held;
        {
            Guard guard(target->lock);
            target->completing.drain(guard);
            if (target->completionContext != p) return;
            target->complete = nullptr;
            target->completed = false;
            held=target->completionContext;
            target->completionContext = nullptr;
        }
        held->release();
    };
    return true;
}
bool XeFramebuffer::requestIdle(const xe::IdleWindow &window) {
    if (!XE_ALLOW_LIVE_HW_START || !lock) return false;
    Guard guard(lock);
    return pipe && pipe->power.running() && pipe->requestIdle(window);
}
bool XeFramebuffer::produced(uint64_t fence, uint64_t ns) {
    Guard guard(lock);
    return pipe && pipe->produced(fence, ns);
}
xe::Panel::Result XeFramebuffer::displayIRQ(xe::DisplayEdges edges, uint64_t ns, bool expired) {
    if (!lock) return xe::Panel::Result::Fault;
    Guard guard(lock);
    if (stopping || !ready || !pipe || !pipe->power.running()) return xe::Panel::Result::Fault;
    auto changes=source.connections();
    auto previous = source.count();
    bool first=pipe->awaitingFrame;
    auto retired=pipe->displayRetired;
    auto result = source.handle(edges, *pipe, ns, expired);
    if (result==xe::Panel::Result::Latched) {
        diag.tileBase=pipe->scanout();
        if (first) report();
    }
    if (changes!=source.connections()) {
        stream={};
        diag.streamConfigured=false;
        control->connected(diag.active && latched({diag.mode,diag.depth}));
    }
    if (result == xe::Panel::Result::Restored) {
        recordCompletion(0);
        report();
    }
    bool display=retired!=pipe->displayRetired;
    if (display) {
        if (pipe->linear()) diag.tileBase=0;
        recordCompletion(0);
    }
    auto sample=interrupts.snapshot(previous!=source.count(),changes!=source.connections());
    finish(guard,display,sample.pipe!=0);
    if (display && (retired==0 || retired==15)) report();
    if (sample.pipe) XE_FIRST("XeFB: pipe VBL deliver\n");
    if (sample.frame || sample.pipe) XE_FIRST("XeFB: VBL deliver\n");
    interrupts.deliver(guard,sample);
    if (sample.frame || sample.pipe) XE_FIRST("XeFB: VBL returned\n");
    return result;
}

IOReturn XeFBClientControl::vendor_doDeviceAttribute(unsigned int selector, unsigned long *input, unsigned long bytes,
                                                     unsigned long *out, unsigned long *size, IOExternalMethodArguments *) {
    XE_FIRST("XeFB: vendor_doDeviceAttribute selector=0x%x\n",selector);
    xe::Control::Result result;
    if (selector==0x988 || selector==0x989) {
        auto fb=OSDynamicCast(XeFramebuffer,getProvider());
        if (!fb || !state.available()) return kIOReturnNotReady;
        result=fb->streamQuery(selector,input,bytes,out,size);
    } else result=state.query(selector,bytes,out,size,input);
    switch (result) {
        case xe::Control::Success: return kIOReturnSuccess;
        case xe::Control::Invalid: return kIOReturnBadArgument;
        case xe::Control::Offline: return kIOReturnNotReady;
        default: return kIOReturnUnsupported;
    }
}
bool XeFBClientControl::start(IOService *p) {
    XE_FIRST("XeFB: control start\n");
    if (!XE_ALLOW_LIVE_HW_START) return false;
    auto fb = OSDynamicCast(XeFramebuffer, p);
    if (!fb || !fb->transactions() || !AppleGraphicsDeviceControl::start(p)) return false;
    state.setOnline(true);
    return true;
}

extern "C" {
// Module loading is independent of the IOService hardware start guard.
static kern_return_t kmodStart(kmod_info_t *, void *) { return KERN_SUCCESS; }
static kern_return_t kmodStop(kmod_info_t *, void *) { return KERN_SUCCESS; }
KMOD_EXPLICIT_DECL(org.hacktion.XeFramebuffer, "0.1.0", kmodStart, kmodStop)
}
