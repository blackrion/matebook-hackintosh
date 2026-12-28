// SPDX-License-Identifier: MIT
#ifndef FLMH_NATIVE_ALLOW_START
#define FLMH_NATIVE_ALLOW_START 0
#endif
static_assert(FLMH_NATIVE_ALLOW_START == 0 || FLMH_NATIVE_ALLOW_START == 1);
#ifdef KERNEL
#include <IOKit/IOService.h>
#include <mach/kmod.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
#if FLMH_NATIVE_ALLOW_START
#include <kern/thread.h>
#include "Intel.hpp"
#include "Acpi.hpp"
#endif
#else
#include "SimService.hpp"
#endif

#include "Board.hpp"
#if FLMH_NATIVE_ALLOW_START
#include "Diag.hpp"
#endif

class FLMHPlatformNative final : public IOService {
    OSDeclareDefaultStructors(FLMHPlatformNative)
#if FLMH_NATIVE_ALLOW_START
    flmh::Board<Acpi> sensors;
    void publishBoard() {
        setProperty("BatteryDeciKelvin",sensors.temperature,32);
        setProperty("Fan0RPM",sensors.rpm[0],32);
        setProperty("Fan1RPM",sensors.rpm[1],32);
        setProperty("KeyboardBacklightLevel",sensors.level,32);
        setProperty("BacklightRestoreFailed",sensors.restoreFailed);
    }
    Intel backend;
    flmh::Hardware<Intel> hw{backend};
    IORecursiveLock *lock=nullptr;
    bool running=false, awake=true, shuttingDown=false;
    unsigned applied=flmh::Policy::invalid;

    using Diag=PlatformDiag;
    Diag diag{}, published{};
    bool busy=false, queued=false, identified=false;
    unsigned epoch=0;
#ifdef KERNEL
    // The public thread_call allocator only offers the high-priority pool.
    // Sleep on an event instead of blocking that pool on firmware.
    bool requested=false;
    static void sampleThread(void *arg,wait_result_t) {
        auto self=static_cast<FLMHPlatformNative *>(arg);
        IORecursiveLockLock(self->lock);
        while (!self->shuttingDown) {
            if (!self->requested) {
                IORecursiveLockSleep(self->lock,&self->requested,THREAD_UNINT);
                continue;
            }
            self->requested=false;
            IORecursiveLockUnlock(self->lock);
            self->drain();
            IORecursiveLockLock(self->lock);
        }
        IORecursiveLockUnlock(self->lock);
        self->release();
        thread_terminate(current_thread());
    }
#else
    friend void simulateService();
    bool delay=false;
#endif

    void snapshot(unsigned extra=0) {
        constexpr auto bad=flmh::Board<Acpi>::unknown;
        diag.cpuid_model=hw.model;
        auto t=hw.measured;
        diag.core_topology=(t.p<<16)|(t.e<<8)|t.threads;
        diag.hwp_enabled=hw.enabled;
        diag.epp_before=hw.before;
        diag.epp_after=hw.after;
        diag.pkg_temp_c=hw.temp;
        diag.acpi_temp_ok=sensors.temperature!=bad;
        diag.acpi_fan_ok=sensors.rpm[0]!=bad && sensors.rpm[1]!=bad;
        diag.acpi_kbd_bl_ok=sensors.level!=bad;
        diag.kbd_bl_level=sensors.level;
        diag.acpi_error=sensors.io.error;
        diag.failure=extra|unsigned(hw.fault);
        if (running && awake) {
            if (diag.ac_power>1) diag.failure|=Diag::UnknownPower;
            if (diag.ac_power<=1 && hw.temp==flmh::Policy::invalid) diag.failure|=Diag::Thermal;
            if (!sensors.active) diag.failure|=Diag::Pending;
            else {
                if (!diag.acpi_temp_ok) diag.failure|=Diag::Temperature;
                if (!diag.acpi_fan_ok) diag.failure|=Diag::Fan;
                if (!diag.acpi_kbd_bl_ok) diag.failure|=Diag::KeyboardIO;
                if (sensors.restoreFailed) diag.failure|=Diag::BacklightRestore;
            }
        }
        if (diag.failure&~Diag::Pending) diag.last_failure=diag.failure&~Diag::Pending;
        if (!diag.same(published) && diag.publish(*this)) published=diag;
    }

    // One retained worker, at most one queued resample. AML never owns the PM lock.
    void schedule() {
        if (!identified || !running || !awake) return;
        queued=true;
        if (busy) return;
        busy=true;
#ifdef KERNEL
        requested=true;
        IORecursiveLockWakeup(lock,&requested,true);
#else
        if (!delay) drain();
#endif
    }
    bool current(unsigned ticket) {
        IORecursiveLockLock(lock);
        bool ok=ticket==epoch && running && awake;
        IORecursiveLockUnlock(lock);
        return ok;
    }
    void drain() {
        IORecursiveLockLock(lock);
        while (queued && running && awake) {
            queued=false;
            unsigned ticket=epoch;
            auto copy=sensors;
            IORecursiveLockUnlock(lock);
            if (copy.active) copy.sample();
            else copy.wake([&]{ return current(ticket); });
            IORecursiveLockLock(lock);
            if (ticket==epoch && running && awake) {
                bool changed=copy.temperature!=sensors.temperature || copy.rpm[0]!=sensors.rpm[0] ||
                    copy.rpm[1]!=sensors.rpm[1] || copy.level!=sensors.level ||
                    copy.restoreFailed!=sensors.restoreFailed;
                sensors=copy;
                if (changed) publishBoard();
                snapshot();
            }
        }
        busy=false;
        IORecursiveLockUnlock(lock);
    }
    static int matches(IOService *p, const char *key, const char *expected) {
        auto obj=p->copyProperty(key);
        auto str=OSDynamicCast(OSString,obj);
        int ok=!obj ? 0 : str && str->isEqualTo(expected) ? 1 : -1;
        if (obj) obj->release();
        return ok;
    }
    static int identity(IOService *source) {
        int m=matches(source,"Manufacturer","HUAWEI");
        int b=matches(source,"DeviceName","FLMH-BAT");
        return m<0 || b<0 ? -1 : m && b;
    }
    void refresh(IOService *source, bool force) {
        using namespace flmh;
        if (!identified && source && awake && running) identified=identity(source)==1;
        auto obj=identified && awake && running && source ? source->copyProperty("ExternalConnected") : nullptr;
        auto ac=OSDynamicCast(OSBoolean,obj);
        Profile profile=ac && ac->isTrue() ? Profile::AC : Profile::Battery;
        if (profile==Profile::AC && getProperty("FLMHInteractive")==kOSBooleanTrue)
            profile=Profile::Interactive;
        bool known=ac!=nullptr;
        if (obj) obj->release();
        diag.ac_power=known ? unsigned(profile!=Profile::Battery) : 2;
        diag.interactive=profile==Profile::Interactive;
        if (!force && known && applied==Policy::target(profile)) return;
        auto previous=hw.measured;
        auto oldDelta=hw.delta;
        auto oldApplied=applied;
        bool oldPending=hw.pending();
        if (!known) hw.restore();
        applied=known && hw.apply(profile) ? Policy::target(profile) : Policy::invalid;
        if (!force && diag.ac_power==published.ac_power && oldApplied==applied &&
            oldPending==hw.pending() && previous.p==hw.measured.p && previous.e==hw.measured.e &&
            previous.threads==hw.measured.threads && oldDelta==hw.delta) return;
        setProperty("CPUIDPCores",hw.measured.p,32);
        setProperty("CPUIDECores",hw.measured.e,32);
        setProperty("CPUIDThreads",hw.measured.threads,32);
        setProperty("HWPVerified",applied!=Policy::invalid);
        setProperty("ExternalConnected",known && profile!=Profile::Battery);
        setProperty("AppliedEPP",applied,32);
        setProperty("PackageThermalDelta",hw.delta,32);
        setProperty("PolicyValid",applied!=Policy::invalid);
        setProperty("RestorePending",applied==Policy::invalid && hw.pending());
    }
public:
#ifdef KERNEL
    IOReturn setProperties(OSObject *props) override {
        if (IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator)
            !=kIOReturnSuccess) return kIOReturnNotPrivileged;
        auto dict=OSDynamicCast(OSDictionary,props);
        auto n=dict && dict->getCount()==1 ?
            OSDynamicCast(OSNumber,dict->getObject("KeyboardBacklightLevel")) : nullptr;
        if (!n || n->unsigned64BitValue()>2) return kIOReturnBadArgument;
        return setLevel(n->unsigned32BitValue());
    }
#endif
    IOReturn setLevel(unsigned level) {
        if (!lock || level>2) return kIOReturnBadArgument;
        IORecursiveLockLock(lock);
        if (!running || !awake || busy || !sensors.active) {
            IORecursiveLockUnlock(lock);
            return kIOReturnError;
        }
        busy=true;
        unsigned ticket=epoch;
        auto copy=sensors;
        IORecursiveLockUnlock(lock);
        copy.io.error=0;
        bool ok=copy.set(level,[&]{ return current(ticket); });
        IORecursiveLockLock(lock);
        if (ticket==epoch && running && awake) {
            sensors=copy;
            diag.step=Diag::Keyboard;
            publishBoard();
            snapshot(ok ? 0u : unsigned(Diag::KeyboardIO));
        } else ok=false;
        busy=false;
        if (queued) schedule();
        IORecursiveLockUnlock(lock);
        return ok ? kIOReturnSuccess : kIOReturnError;
    }
    bool failed() {
        diag.step=Diag::Failed;
        snapshot(Diag::Startup);
        return false;
    }
    bool start(IOService *p) override {
        if (!p || lock) return false;
        int id=identity(p);
        if (id<0) return failed();
        identified=id==1;
        if (!(lock=IORecursiveLockAlloc())) return failed();
        if (!IOService::start(p)) return failed();
        PMinit();
        p->joinPMtree(this);
        static IOPMPowerState states[] = {
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {
            stop(p);
            return failed();
        }
#ifdef KERNEL
        thread_t worker;
        retain();
        if (kernel_thread_start(sampleThread,this,&worker)!=KERN_SUCCESS) {
            release();
            stop(p);
            return failed();
        }
        thread_deallocate(worker);
#endif
        IORecursiveLockLock(lock);
        running=!shuttingDown;
        bool ok=running;
        diag.step=Diag::Start;
        refresh(p,true);
        publishBoard();
        snapshot();
        schedule();
        IORecursiveLockUnlock(lock);
        if (!ok) stop(p);
        return ok;
    }
    void quiesce() {
        if (!lock) return;
        IORecursiveLockLock(lock);
        shuttingDown=true;
#ifdef KERNEL
        IORecursiveLockWakeup(lock,&requested,true);
#endif
        running=awake=queued=false;
        ++epoch;
        sensors.reset();
        publishBoard();
        refresh(nullptr,true);
        if (hw.pending()) refresh(nullptr,true);
        diag.step=Diag::Stop;
        snapshot();
        IORecursiveLockUnlock(lock);
    }
    void systemWillShutdown(IOOptionBits specifier) override {
        quiesce();
        IOService::systemWillShutdown(specifier);
    }
    void stop(IOService *p) override {
        quiesce();
        PMstop();
        IOService::stop(p);
    }
    void free() override {
        if (lock) IORecursiveLockFree(lock);
        IOService::free();
    }
    IOReturn message(UInt32 type, IOService *source, void *arg) override {
        if (!lock || source!=getProvider() || (type!=kIOPMMessageBatteryStatusHasChanged &&
            type!=kIOMessageServicePropertyChange)) return IOService::message(type,source,arg);
        IORecursiveLockLock(lock);
        if (running && awake) {
            diag.step=Diag::Power;
            refresh(source,false);
            snapshot();
            schedule();
        }
        IORecursiveLockUnlock(lock);
        return kIOReturnSuccess;
    }
    IOReturn setPowerState(unsigned long state, IOService *device) override {
        if (!lock || device!=this || state>1) return kIOReturnBadArgument;
        IORecursiveLockLock(lock);
        bool changed=awake!=(state!=0);
        awake=state!=0;
        if (running && changed) {
            ++epoch;
            queued=false;
            diag.step=awake ? Diag::Wake : Diag::Sleep;
            if (!awake) sensors.sleep();
            else ++diag.wake_count;
            refresh(getProvider(),true);
            publishBoard();
            snapshot();
            schedule();
        }
        IORecursiveLockUnlock(lock);
        return IOPMAckImplied;
    }
#else
public:
    bool start(IOService *) override { return false; }
#endif
};
OSDefineMetaClassAndStructors(FLMHPlatformNative, IOService)
#ifdef KERNEL
extern "C" {
__attribute__((visibility("hidden"))) kern_return_t kmodStart(kmod_info_t *, void *) { return KERN_SUCCESS; }
__attribute__((visibility("hidden"))) kern_return_t kmodStop(kmod_info_t *, void *) { return KERN_SUCCESS; }
KMOD_EXPLICIT_DECL(org.hacktion.FLMHPlatformNative, "0.1.0", kmodStart, kmodStop)
}
#endif
