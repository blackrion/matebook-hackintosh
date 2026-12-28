// SPDX-License-Identifier: MIT
#pragma once
#ifdef KERNEL
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSData.h>
#include "Ports.hpp"
#else
#include "../tests/Kit.hpp"
#endif
#include "I8042.hpp"
#include "../core/InputBuffer.hpp"

#ifndef FLMH_KBD_ALLOW_START
#define FLMH_KBD_ALLOW_START 0
#endif
static_assert(FLMH_KBD_ALLOW_START==0 || FLMH_KBD_ALLOW_START==1);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class FLMHKeyboard : public IOHIDDevice {
#pragma clang diagnostic pop
    OSDeclareDefaultStructors(FLMHKeyboard)
#if FLMH_KBD_ALLOW_START
    flmh::InputBuffer<30> buffer;
    IOService *padTarget=nullptr;
    uint8_t requested=0;
    static constexpr unsigned capacity=32;
    OSArray *history=nullptr;
    OSNumber *slots[capacity+1]{};
    uint64_t total=0;
    bool publishHistory() {
        history=OSArray::withCapacity(capacity+1);
        if (!history) return false;
        for (auto &slot:slots) {
            slot=OSNumber::withNumber(0ULL,64);
            if (!slot) return false;
            bool ok=history->setObject(slot);
            slot->release(); // history owns every published number
            if (!ok) return false;
        }
        return setProperty("FLMHUnknownScans",history);
    }
public:
    void free() override {
        buffer.clear();
        OSSafeReleaseNULL(padTarget);
        OSSafeReleaseNULL(history);
        IOHIDDevice::free();
    }
    // One work-loop writer. Index zero is the count, followed by raw codes.
    void recordUnknown(uint32_t raw) {
        slots[1+total%capacity]->setValue(raw);
        slots[0]->setValue(++total);
    }
    // One work-loop writer. Publish immutable snapshots outside the IRQ path.
    uint64_t keyboardFrames=0,consumerFrames=0,irqCount=0,recoveries=0;
    bool dirty=true;
    void snapshot(uint16_t lastE0,uint64_t ledSyncs) {
        if (!dirty) return;
        auto *d=OSDictionary::withCapacity(7);
        if (!d) return;
        auto add=[&](const char *name,uint64_t value) {
            auto *n=OSNumber::withNumber(value,64);
            if (!n) return false;
            bool ok=d->setObject(name,n);
            n->release();
            return ok;
        };
        if (add("keyboard_frames",keyboardFrames) && add("consumer_frames",consumerFrames) &&
            add("unknown_scans",total) && add("last_e0",lastE0) && add("led_syncs",ledSyncs) &&
            add("irq1",irqCount) && add("recoveries",recoveries) &&
            setProperty("FLMHKeyboardStats",d)) dirty=false;
        d->release();
    }
    static bool report(void *ctx,const uint8_t *data,unsigned size) {
        auto *self=static_cast<FLMHKeyboard *>(ctx);
        if (!self->buffer.submit(self,data,size)) return false;
        ++(data[0]==1 ? self->keyboardFrames : self->consumerFrames);
        self->dirty=true;
        return true;
    }
    // Match outside IRQ1, including late publication after keyboard startup.
    void refreshPad() {
        auto *match=serviceMatching("FLMHLpss");
        if (!match) return;
        auto *next=copyMatchingService(match);
        match->release();
        OSSafeReleaseNULL(padTarget);
        padTarget=next;
    }
    static void press(void *ctx,uint64_t us) {
        auto *self=static_cast<FLMHKeyboard *>(ctx);
        if (self->padTarget)
            self->padTarget->message(flmh::typingMessage,self,
                                     reinterpret_cast<void *>(uintptr_t(us)));
    }
    uint8_t leds() const { return __atomic_load_n(&requested,__ATOMIC_RELAXED); }
    using IOHIDDevice::setReport;
    IOReturn setReport(IOMemoryDescriptor *buf,IOHIDReportType type,IOOptionBits options) override {
        uint8_t out[2]{};
        if (!buf || type!=kIOHIDReportTypeOutput || buf->getLength()!=2 ||
            (options&255)>1 || buf->readBytes(0,out,2)!=2 || out[0]!=1)
            return kIOReturnBadArgument;
        // HID output may re-enter during handleReport. Defer port I/O to tick.
        __atomic_store_n(&requested,out[1]&7,__ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }
#endif
public:
    bool start(IOService *provider) override {
#if FLMH_KBD_ALLOW_START
        return buffer.prepare() && publishHistory() && IOHIDDevice::start(provider);
#else
        (void)provider;
        return false;
#endif
    }
    OSString *newTransportString() const override { return OSString::withCString("PS/2"); }
    // Local PS/2 identity, independent of the Apple trackpad personality.
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x464c,32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0x4d48,32); }
    OSString *newProductString() const override { return OSString::withCString("FLMH Built-in Keyboard"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Hacktion"); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        static const uint8_t descriptor[]={
            // Keyboard: ID 1, 232 bits indexed by usage (including modifiers).
            5,1,9,6,0xa1,1,0x85,1,5,7,0x19,0,0x29,0xe7,
            0x15,0,0x25,1,0x75,1,0x95,0xe8,0x81,2,
            5,8,0x19,1,0x29,3,0x95,3,0x91,2,0x95,5,0x91,3,0xc0,
            // Consumer control: ID 2, one little-endian selector.
            5,12,9,1,0xa1,1,0x85,2,0x19,0,0x2a,0x2a,2,
            0x15,0,0x26,0x2a,2,0x75,16,0x95,1,0x81,0,0xc0
        };
        *out=IOBufferMemoryDescriptor::withBytes(descriptor,sizeof descriptor,kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
};
