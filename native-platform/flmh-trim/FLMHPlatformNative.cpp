// SPDX-License-Identifier: MIT
#ifdef KERNEL
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSNumber.h>
#else
#include "SimService.hpp"
#endif
#include "Policy.hpp"

#ifndef FLMH_NATIVE_ALLOW_START
#define FLMH_NATIVE_ALLOW_START 0
#endif
static_assert(FLMH_NATIVE_ALLOW_START == 0 || FLMH_NATIVE_ALLOW_START == 1);

class FLMHPlatformNative final : public IOService {
    OSDeclareDefaultStructors(FLMHPlatformNative)
#if FLMH_NATIVE_ALLOW_START
    flmh::Policy policy;
    // No fabricated topology defaults. Requires an independently verified provider.
    static unsigned value(IOService *provider, const char *key) {
        OSObject *obj = provider->copyProperty(key);
        auto number = OSDynamicCast(OSNumber, obj);
        unsigned result = number && number->unsigned64BitValue() <= 255 ?
                          number->unsigned32BitValue() : flmh::Policy::invalid;
        if (obj) obj->release();
        return result;
    }
    bool refresh(IOService *p) {
        policy.sleep();
        if (!p || !policy.wake({value(p,"FLMHP"),value(p,"FLMHE"),value(p,"FLMHThreads")},
                               value(p,"FLMHHWP")==1)) return false;
        if (!policy.select(static_cast<flmh::Profile>(value(p,"FLMHProfile")),0,255)) {
            policy.sleep();
            return false;
        }
        return true;
    }
    void report() {
        setProperty("ProposedEPP", policy.epp(), 32);
        setProperty("PolicyValid", policy.epp()!=flmh::Policy::invalid);
    }
public:
    bool start(IOService *p) override {
        if (!refresh(p) || !IOService::start(p)) return false;
        report();
        PMinit();
        p->joinPMtree(this);
        static IOPMPowerState states[] = {
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {
            stop(p);
            return false;
        }
        return true;
    }
    void stop(IOService *p) override {
        PMstop();
        policy.sleep();
        report();
        IOService::stop(p);
    }
    IOReturn setPowerState(unsigned long state, IOService *device) override {
        if (device!=this || state>1) return kIOReturnBadArgument;
        if (state) refresh(getProvider());
        else policy.sleep();
        report();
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
