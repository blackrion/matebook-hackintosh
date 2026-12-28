// SPDX-License-Identifier: MIT
#ifndef FLMH_NATIVE_ALLOW_START
#define FLMH_NATIVE_ALLOW_START 0
#endif
static_assert(FLMH_NATIVE_ALLOW_START == 0 || FLMH_NATIVE_ALLOW_START == 1);
#ifdef KERNEL
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
#if FLMH_NATIVE_ALLOW_START
#include "Intel.hpp"
#endif
#else
#include "SimService.hpp"
#endif

class FLMHPlatformNative final : public IOService {
    OSDeclareDefaultStructors(FLMHPlatformNative)
#if FLMH_NATIVE_ALLOW_START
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
        setProperty("AppliedEPP",applied,32);
        setProperty("PackageThermalDelta",hw.delta,32);
        setProperty("PolicyValid",applied!=Policy::invalid);
        setProperty("RestorePending",applied==Policy::invalid && hw.pending());
    }
public:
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
        IORecursiveLockUnlock(lock);
        if (!ok) stop(p);
        return ok;
    }
    void quiesce() {
        IORecursiveLockLock(lock);
        shuttingDown=true;
        running=awake=false;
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
        if (running && awake) refresh(source,false);
        IORecursiveLockUnlock(lock);
        return kIOReturnSuccess;
    }
    IOReturn setPowerState(unsigned long state, IOService *device) override {
        if (device!=this || state>1) return kIOReturnBadArgument;
        IORecursiveLockLock(lock);
        awake=state!=0;
        if (running) refresh(getProvider(),true);
        IORecursiveLockUnlock(lock);
        return IOPMAckImplied;
    }
#else
public:
    bool start(IOService *) override { return false; }
#endif
};
OSDefineMetaClassAndStructors(FLMHPlatformNative, IOService)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHPlatformNative, "0.1.0", nullptr, nullptr)
}
