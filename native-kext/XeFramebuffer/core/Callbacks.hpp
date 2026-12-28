// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include "Modes.hpp"
namespace xe {
// A single serialized workloop is the producer. The owner lock protects
// admission and sleep/wakeup, never the invocation or the final release.
// A callback may unregister itself or synchronously stop its owner.
class CallbackFlight {
    void *owner=nullptr;
public:
    bool busy() const { return owner!=nullptr; }
    template<class Lock> void drain(Lock &lock) {
        while (owner && owner!=lock.thread()) lock.sleep(this);
    }
    template<class Lock, class Action> void run(Lock &lock, Action action) {
        owner=lock.thread();
        lock.unlock();
        action();
        lock.lock();
        owner=nullptr;
        lock.wake(this);
    }
};
// Serialized by the framebuffer's recursive lock. Never recycle a cookie.
template<class Target> class VBlankCallback {
    using Proc = void (*)(Target *, void *);
    Proc proc = nullptr;
    Target *target = nullptr;
    void *ref = nullptr;
    uintptr_t generation = 0;
    bool enabled = false;
public:
    uintptr_t install(Proc fn, Target *t, void *r) {
        if (proc || !fn || generation == (UINTPTR_MAX >> 2)) return 0;
        proc = fn;
        target = t;
        ref = r;
        enabled = true;
        return ++generation;
    }
    bool enable(uintptr_t id, bool state) {
        if (!proc || id != generation) return false;
        enabled = state;
        return true;
    }
    bool remove(uintptr_t id) {
        if (!enable(id, false)) return false;
        clear();
        return true;
    }
    void clear() { proc = nullptr; target = nullptr; ref = nullptr; enabled = false; }
    CallbackFlight flight;
    uintptr_t cookie() const { return enabled && proc ? generation : 0; }
    template<class Lock> void deliver(Lock &lock, uintptr_t expected) {
        if (!expected || cookie()!=expected || flight.busy()) return;
        auto call=proc;
        auto object=target;
        auto arg=ref;
        if (object) object->retain();
        flight.run(lock,[&] {
            call(object,arg);
            if (object) object->release();
        });
    }
};

// 25G342 registers two independent VBL consumers on the same physical
// source. IOFramebuffer throttles its own callback. Family2 starts disabled
// and arms its own cookie for transactions. Snapshot both before any upcall.
template<class Target> class DisplayInterrupts {
    VBlankCallback<Target> slots[3];
public:
    enum Channel : unsigned { Frame, Pipe, Connect };
    using Proc = void (*)(Target *, void *);
    uintptr_t install(Channel channel,Proc fn,Target *target,void *ref) {
        auto token=slots[channel].install(fn,target,ref);
        // Do not expose an edge between registration and 0x4a73c.
        if (channel==Pipe && token) slots[Pipe].enable(token,false);
        return token ? (token<<2)|channel : 0;
    }
    bool enable(uintptr_t token,bool state) {
        return (token&3)<3 && slots[token&3].enable(token>>2,state);
    }
    template<class Lock> bool remove(Lock &lock,uintptr_t token) {
        if ((token&3)==3) return false;
        auto &slot=slots[token&3];
        if (!slot.remove(token>>2)) return false;
        slot.flight.drain(lock);
        return true;
    }
    template<class Lock> void close(Lock &lock) {
        for (auto &slot:slots) slot.clear();
        for (auto &slot:slots) slot.flight.drain(lock);
    }
    struct Snapshot { uintptr_t frame,pipe,connection; };
    Snapshot snapshot(bool blank,bool connection) const {
        return {blank ? slots[Frame].cookie():0, blank ? slots[Pipe].cookie():0,
                connection ? slots[Connect].cookie():0};
    }
    template<class Lock> void deliver(Lock &lock,Snapshot sample) {
        slots[Connect].deliver(lock,sample.connection);
        slots[Frame].deliver(lock,sample.frame);
        slots[Pipe].deliver(lock,sample.pipe);
    }
};

class Control {
    bool online = false, connected = true, eightBitLink = false;
    unsigned timingID=0;
public:
    enum Result { Success, Offline, Invalid, Unsupported };
    bool available() const {
        return __atomic_load_n(&online,__ATOMIC_ACQUIRE) && __atomic_load_n(&connected,__ATOMIC_ACQUIRE);
    }
    void setLink(unsigned bits) { eightBitLink=bits==8; } // Before setOnline(true).
    void setTiming(unsigned id) { __atomic_store_n(&timingID,id,__ATOMIC_RELEASE); }
    void setConnected(bool value) { __atomic_store_n(&connected,value,__ATOMIC_RELEASE); }
    void setOnline(bool state) { __atomic_store_n(&online, state, __ATOMIC_RELEASE); }
    Result query(unsigned selector, unsigned long inputBytes, void *output, unsigned long *size, const void *input = nullptr) const {
        if (!__atomic_load_n(&online, __ATOMIC_ACQUIRE)) return Offline;
        if (selector==0x921) {
            // ICL GetLinkConfig (0x801f8): zero-based framebuffer, one-based port.
            // 0x805d4..0x806ea copies detailed V2 from +12, omitting reservedA.
            if (!input || inputBytes<4) return Invalid;
            uint32_t index;
            __builtin_memcpy(&index,input,4);
            if (index) return Unsupported;
            if (!output || !size || *size<0xb0) return Invalid;
            Scanout mode{__atomic_load_n(&timingID,__ATOMIC_ACQUIRE),0};
            if (!mode.valid() || !__atomic_load_n(&connected,__ATOMIC_ACQUIRE)) return Offline;
            IODetailedTimingInformationV2 timing{};
            static_assert(sizeof(timing)==0xa0 && __builtin_offsetof(IODetailedTimingInformationV2,
                          horizontalScaledInset)==12);
            mode.timing(timing);
            timing.numLinks=1;
            timing.pixelEncoding=kIOPixelEncodingRGB444;
            timing.bitsPerColorComponent=eightBitLink ? kIOBitsPerColorComponent8 : kIOBitsPerColorComponent10;
            timing.colorimetry=kIOColorimetryNativeRGB;
            timing.dynamicRange=kIODynamicRangeSDR;
            uint8_t *out=static_cast<uint8_t *>(output);
            const uint32_t header[]={0,~0u,9,0}, address[]={1,0,1};
            __builtin_memcpy(out,header,sizeof(header));
            __builtin_memcpy(out+16,reinterpret_cast<const uint8_t *>(&timing)+12,0x94);
            __builtin_memcpy(out+0xa4,address,sizeof(address));
            *size=0xb0;
            return Success;
        }
        // ICL 0xa6c20[5] -> 0xa67e8 -> GetPortStatus 0x810b0.
        // Only the one-based internal port is exposed. Read before writing (in-place allowed).
        // 0xa6c44[1] -> 0xa6aea -> GetPortCapability 0x822a0.
        // Baseline only, no optional controller flag bits at 0x82304/0x82318.
        if (selector == 0x925 || selector == 0x941) {
            const unsigned n = selector == 0x925 ? 12 : 16;
            if (!input || inputBytes < 4 || !output || !size || *size < n) return Invalid;
            uint32_t port;
            __builtin_memcpy(&port,input,4);
            if (port != 1) return Unsupported;
            const uint32_t status[4] = {port,0,selector==0x925 ? unsigned(__atomic_load_n(&connected,__ATOMIC_ACQUIRE)) : 0x0101001au,13};
            __builtin_memcpy(output,status,n);
            *size = n;
            return Success;
        }
        if (selector != 1 && selector != 0x980) return Unsupported;
        unsigned n = selector == 1 ? 0x2c : 0xdc;
        if (inputBytes || !output || !size || *size < n) return Invalid;
        auto out = static_cast<uint8_t *>(output);
        __builtin_memset(out, 0, n);
        if (selector == 1) {
            // ICL a66e4..a6731. Report our own name and PCI vendor.
            constexpr uint32_t version = 0x10000, vendor = 0x8086, count = 1;
            __builtin_memcpy(out, &version, 4);
            __builtin_memcpy(out+4, "XeFramebuffer", sizeof("XeFramebuffer"));
            __builtin_memcpy(out+36, &vendor, 4);
            __builtin_memcpy(out+40, &count, 4);
        } else {
            // 800ba..801f7. No external port or controller pointers exported.
            constexpr uint64_t revision = 0x300000002ULL;
            constexpr uint32_t count = 1;
            __builtin_memcpy(out+0x28, &revision, 8);
            __builtin_memcpy(out+0x30, &count, 4);
        }
        *size = n;
        return Success;
    }
};
}
