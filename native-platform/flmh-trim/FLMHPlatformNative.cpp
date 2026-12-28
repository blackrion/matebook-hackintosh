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
#include "Intel.hpp"
#include "Acpi.hpp"
#endif
#else
#include "SimService.hpp"
#endif

#include "Board.hpp"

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

    static bool matches(IOService *p, const char *key, const char *expected) {
        auto obj=p->copyProperty(key);
        auto str=OSDynamicCast(OSString,obj);
        bool ok=str && str->isEqualTo(expected);
        if (obj) obj->release();
        return ok;
    }
    void refresh(IOService *source, bool force) {
        using namespace flmh;
        auto obj=awake && running && source ? source->copyProperty("ExternalConnected") : nullptr;
        auto ac=OSDynamicCast(OSBoolean,obj);
        Profile profile=ac && ac->isTrue() ? Profile::AC : Profile::Battery;
        if (profile==Profile::AC && getProperty("FLMHInteractive")==kOSBooleanTrue)
            profile=Profile::Interactive;
        bool known=ac!=nullptr;
        if (obj) obj->release();
        if (!force && known && applied==Policy::target(profile)) return;
        if (!known) hw.restore();
        applied=known && hw.apply(profile) ? Policy::target(profile) : Policy::invalid;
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
        bool ok=running && awake && sensors.set(level);
        publishBoard();
        IORecursiveLockUnlock(lock);
        return ok ? kIOReturnSuccess : kIOReturnError;
    }
    bool start(IOService *p) override {
        if (!p || !matches(p,"Manufacturer","HUAWEI") || !matches(p,"DeviceName","FLMH-BAT") ||
            !(lock=IORecursiveLockAlloc()) || !IOService::start(p)) return false;
        PMinit();
        p->joinPMtree(this);
        static IOPMPowerState states[] = {
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {
            stop(p);
            return false;
        }
        IORecursiveLockLock(lock);
        running=!shuttingDown;
        refresh(p,true);
        bool ok=applied!=flmh::Policy::invalid;
        if (ok) {
            sensors.wake();
            publishBoard();
        }
        IORecursiveLockUnlock(lock);
        if (!ok) stop(p);
        return ok;
    }
    void quiesce() {
        IORecursiveLockLock(lock);
        shuttingDown=true;
        running=awake=false;
        sensors.reset();
        publishBoard();
        refresh(nullptr,true);
        if (hw.pending()) refresh(nullptr,true);
        if (hw.pending()) IOLog("FLMHPlatformNative: incomplete EPP restore\n");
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
            refresh(source,false);
            sensors.sample();
            publishBoard();
        }
        IORecursiveLockUnlock(lock);
        return kIOReturnSuccess;
    }
    IOReturn setPowerState(unsigned long state, IOService *device) override {
        if (device!=this || state>1) return kIOReturnBadArgument;
        IORecursiveLockLock(lock);
        awake=state!=0;
        if (running) {
            if (!awake) sensors.sleep();
            refresh(getProvider(),true);
            if (awake) sensors.wake();
            publishBoard();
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
