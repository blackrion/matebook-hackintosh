// SPDX-License-Identifier: MIT
// Host-only test doubles for the IOService calls used by this prototype.
#pragma once
#include <cassert>
#include <cstring>
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
#define KMOD_EXPLICIT_DECL(id, version, start, stop)
#define OSDynamicCast(type, obj) dynamic_cast<type *>(obj)
using IOReturn = int;
constexpr int kIOReturnSuccess = 0, kIOReturnBadArgument = -1, IOPMAckImplied = 0;
constexpr unsigned kIOPMPowerOn = 1, kIOPMDeviceUsable = 2;
struct IOPMPowerState { unsigned a,b,c,d,e,f,g,h,i,j,k,l; };
struct OSObject {
    virtual ~OSObject() = default;
    int references = 0;
    void release() { assert(references > 0); --references; }
};
struct OSNumber : OSObject {
    unsigned long long value = 0;
    auto unsigned64BitValue() const { return value; }
    unsigned unsigned32BitValue() const { return static_cast<unsigned>(value); }
};
struct IOService {
    OSNumber numbers[5];
    IOService *provider = nullptr;
    bool valid = false, pm = false, failPM = false;
    unsigned proposed = 0;
    virtual ~IOService() = default;
    virtual bool start(IOService *p) { provider = p; return true; }
    virtual void stop(IOService *) { provider = nullptr; }
    virtual IOReturn setPowerState(unsigned long, IOService *) { return -1; }
    IOService *getProvider() { return provider; }
    OSObject *copyProperty(const char *key) {
        const char *keys[] = {"FLMHP","FLMHE","FLMHThreads","FLMHHWP","FLMHProfile"};
        for (unsigned i=0; i<5; ++i) {
            if (!std::strcmp(key,keys[i])) {
                ++numbers[i].references;
                return &numbers[i];
            }
        }
        return nullptr;
    }
    void setProperty(const char *key, unsigned value, unsigned bits) {
        assert(!std::strcmp(key,"ProposedEPP") && bits==32);
        proposed = value;
    }
    void setProperty(const char *key, bool value) {
        assert(!std::strcmp(key,"PolicyValid"));
        valid = value;
    }
    void PMinit() { assert(!pm); pm = true; }
    void PMstop() { assert(pm); pm = false; }
    void joinPMtree(IOService *device) { assert(device->provider==this && device->pm); }
    int registerPowerDriver(IOService *device, IOPMPowerState *, unsigned count) {
        assert(device==this && pm && count==2);
        return failPM ? -1 : 0;
    }
};
