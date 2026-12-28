// SPDX-License-Identifier: MIT
#pragma once
#include <cassert>
#include <cstring>
#include <mutex>
#include <atomic>
#include <thread>
#include <map>
#include <string>
struct OSNumber {
    unsigned value;
    static OSNumber *withNumber(unsigned n,unsigned) { return new OSNumber{n}; }
    void release() { delete this; }
};
struct OSDictionary {
    std::map<std::string,unsigned> fields;
    static OSDictionary *withCapacity(unsigned) { return new OSDictionary; }
    bool setObject(const char *key, OSNumber *n) { fields[key]=n->value; return true; }
    void release() { delete this; }
};
#include "Hardware.hpp"
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
#define OSDynamicCast(type, obj) dynamic_cast<type *>(obj)
using IOReturn = int;
using UInt32 = unsigned;
using IOOptionBits = unsigned;
using IORecursiveLock = std::recursive_mutex;
inline IORecursiveLock *IORecursiveLockAlloc() { return new IORecursiveLock; }
inline void IORecursiveLockFree(IORecursiveLock *p) { delete p; }
inline void IORecursiveLockLock(IORecursiveLock *p) { p->lock(); }
inline void IORecursiveLockUnlock(IORecursiveLock *p) { p->unlock(); }
inline void IOLog(const char *) {}
constexpr int kIOReturnSuccess=0, kIOReturnBadArgument=-1, IOPMAckImplied=0;
constexpr unsigned kIOPMPowerOn=1, kIOPMDeviceUsable=2;
constexpr unsigned kIOPMMessageBatteryStatusHasChanged=3, kIOMessageServicePropertyChange=4;
struct IOPMPowerState { unsigned a,b,c,d,e,f,g,h,i,j,k,l; };
struct OSObject {
    virtual ~OSObject() { assert(!references); }
    int references=0;
    void release() { assert(references>0); --references; }
};
struct OSString : OSObject {
    const char *value;
    explicit OSString(const char *s):value(s) {}
    bool isEqualTo(const char *s) const { return !std::strcmp(value,s); }
};
struct OSBoolean : OSObject {
    bool value=true;
    bool isTrue() const { return value; }
};
inline OSBoolean yes;
inline auto kOSBooleanTrue=&yes;
struct IOService {
    std::map<std::string,unsigned> diag;
    unsigned publications=0;
    bool setProperty(const char *name, OSDictionary *d) {
        assert(!std::strcmp(name,"FLMHPlatformDiag"));
        diag=d->fields;
        ++publications;
        return true;
    }
    OSString maker{"HUAWEI"}, battery{"FLMH-BAT"};
    OSBoolean ac;
    IOService *provider=nullptr;
    bool valid=false, pm=false, failPM=false, known=true, interactive=false, pending=false;
    unsigned appliedValue=256, thermalDelta=256;
    virtual ~IOService() = default;
    virtual bool start(IOService *p) { provider=p; return true; }
    virtual void stop(IOService *) { provider=nullptr; }
    virtual void free() {}
    virtual void systemWillShutdown(IOOptionBits) {}
    virtual IOReturn message(UInt32,IOService *,void *) { return -1; }
    virtual IOReturn setPowerState(unsigned long, IOService *) { return -1; }
    IOService *getProvider() { return provider; }
    OSObject *getProperty(const char *) { return interactive ? kOSBooleanTrue : nullptr; }
    OSObject *copyProperty(const char *key) {
        OSObject *obj=nullptr;
        if (!std::strcmp(key,"ExternalConnected") && known) obj=&ac;
        if (!std::strcmp(key,"Manufacturer")) obj=&maker;
        if (!std::strcmp(key,"DeviceName")) obj=&battery;
        if (obj) ++obj->references;
        return obj;
    }
    void setProperty(const char *key, unsigned value, unsigned bits) {
        assert(bits==32);
        if (!std::strcmp(key,"AppliedEPP")) appliedValue=value;
        else if (!std::strcmp(key,"PackageThermalDelta")) thermalDelta=value;
    }
    void setProperty(const char *key, bool value) {
        if (!std::strcmp(key,"PolicyValid")) valid=value;
        else if (!std::strcmp(key,"RestorePending")) pending=value;
    }
    void PMinit() { assert(!pm); pm=true; }
    void PMstop() { assert(pm); pm=false; }
    void joinPMtree(IOService *device) { assert(device->provider==this && device->pm); }
    int registerPowerDriver(IOService *device, IOPMPowerState *, unsigned count) {
        assert(device==this && pm && count==2);
        return failPM ? -1 : 0;
    }
};

struct Intel {
    using Word=flmh::Word;
    bool writable=true;
    unsigned current=0, count=16, writes=0, fault=99, disabled=99, duplicate=99;
    unsigned badLeaf=0xdead, failRead=0, badCpu=7, badWrite=99;
    Word values[17]{}, caps=0x040d2039, status=0x00190000;
    static Word initial(unsigned i) { return 0x1000000000002d04ULL | (Word(i+80)<<24); }
    Intel() { for (unsigned i=0;i<17;++i) values[i]=initial(i); }
    unsigned index() const { return current; }
    void each(void (*fn)(void *), void *arg) {
        for (current=0;current<count;++current) fn(arg);
    }
    flmh::Leaf cpuid(unsigned leaf) const {
        if (leaf==badLeaf && current==badCpu) return {};
        switch (leaf) {
            case 0: return {0x23,0x756e6547,0x6c65746e,0x49656e69};
            case 1: return {0xa06a4,0,0,32};
            case 6: return {0xdf8ff7,0,0,0};
            case 7: return {0,0,0,0x8000};
            case 0x1a: return {current<8 ? 0x40000000u : 0x20000000u,0,0,0};
            case 0x1f: return {1,current<8 ? 2u : 1u,256,
                               current==duplicate ? 0u : current<8 ? current : 2*current};
            case 0x80000000: return {0x80000004,0,0,0};
            case 0x80000002: return {0x65746e49,0x2952286c,0x726f4320,0x4d542865};
            case 0x80000003: return {0x6c552029,0x20617274,0x32312035,0x4835};
            default: return {};
        }
    }
    bool read(unsigned reg, Word &value) {
        if (reg==failRead && current==badCpu) return false;
        switch (reg) {
            case flmh::enable: value=current!=disabled; break;
            case flmh::capabilities: value=caps; break;
            case flmh::request: value=values[current]; break;
            case flmh::tempTarget: value=110u<<16; break;
            case flmh::thermal: value=status; break;
            default: assert(false);
        }
        return true;
    }
    bool writeRequest(Word v) {
        assert(!((v^values[current])&~flmh::mask));
        ++writes;
        if (current==fault) { fault=99; return false; }
        values[current]=v;
        if (current==badWrite) { values[current]^=1ULL<<24; badWrite=99; }
        return true;
    }
};

#include "SimAcpi.hpp"
constexpr int kIOReturnError=-2;
struct Acpi {
    unsigned error=0;
    unsigned dk=2981, percent=50, fail=0, writes=0;
    bool mismatch=false, status=false;
    static inline std::atomic<bool> waiting{false}, hold{false};
    firmware::Acpi transport;
    unsigned battery() {
        if (hold.load()) {
            waiting=true;
            while (hold.load()) std::this_thread::yield();
        }
        if (firmware::fault==firmware::Normal) return dk;
        transport.error=0;
        auto result=transport.battery();
        error=transport.error;
        return unsigned(result);
    }
    bool wmaa(unsigned op, unsigned arg, unsigned char *out, unsigned size) {
        if (firmware::fault!=firmware::Normal) {
            bool ok=transport.wmaa(op,arg,out,size);
            error=transport.error;
            return ok;
        }
        if (op==fail) return false;
        out[0]=status;
        if (op==7) {
            assert(size==1 && !(arg%2) && arg<=4);
            ++writes;
            if (!mismatch && !status) percent=25*arg;
        } else {
            assert(size==3 && (op==6 || op==8));
            if (op==6) { assert(!arg); out[2]=percent; }
            else { assert(arg<2); out[1]=arg ? 0x34 : 0; out[2]=arg ? 0x12 : 0; }
        }
        return true;
    }
};
