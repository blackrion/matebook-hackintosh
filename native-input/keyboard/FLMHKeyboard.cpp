// SPDX-License-Identifier: MIT
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include "Set1.hpp"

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
    static bool report(void *ctx,const uint8_t *data,unsigned size) {
        auto *buf=IOBufferMemoryDescriptor::withBytes(data,size,kIODirectionNone);
        if (!buf) return false;
        auto status=static_cast<FLMHKeyboard *>(ctx)->handleReport(buf,kIOHIDReportTypeInput);
        buf->release();
        return status==kIOReturnSuccess;
    }
    static void press(void *ctx,uint64_t us) {
        auto *match=serviceMatching("FLMHLpss");
        if (!match) return;
        auto *pad=copyMatchingService(match);
        match->release();
        if (pad) {
            pad->message(flmh::typingMessage,static_cast<FLMHKeyboard *>(ctx),
                         reinterpret_cast<void *>(uintptr_t(us)));
            pad->release();
        }
    }
    flmh::Set1 keyboard{{this,report,press}};
#endif
public:
    bool start(IOService *provider) override {
        return FLMH_KBD_ALLOW_START && IOHIDDevice::start(provider);
    }
#if FLMH_KBD_ALLOW_START
    // Synchronous provider workloop only. No polling, port or IRQ ownership.
    IOReturn message(UInt32 type,IOService *sender,void *arg) override {
        if (sender && sender==getProvider()) {
            const auto now=mach_absolute_time()/1000;
            bool ok;
            switch (type) {
            case iokit_vendor_specific_msg(1):
                ok=keyboard.byte(uint8_t(reinterpret_cast<uintptr_t>(arg)),now);
                break;
            case iokit_vendor_specific_msg(2): // sleep, wake or FIFO loss
                ok=keyboard.releaseAllKeys();
                break;
            case iokit_vendor_specific_msg(3):
                ok=keyboard.tick(now);
                break;
            case iokit_vendor_specific_msg(4): // EC make
            case iokit_vendor_specific_msg(5): // EC break, bindings empty by default
                ok=keyboard.ec(uint16_t(reinterpret_cast<uintptr_t>(arg)),
                               type==iokit_vendor_specific_msg(4),now);
                break;
            default: return IOHIDDevice::message(type,sender,arg);
            }
            return ok ? kIOReturnSuccess : kIOReturnError;
        }
        return IOHIDDevice::message(type,sender,arg);
    }
    void stop(IOService *provider) override {
        keyboard.releaseAllKeys();
        IOHIDDevice::stop(provider);
    }
#endif
    OSString *newTransportString() const override { return OSString::withCString("PS/2"); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        static const uint8_t descriptor[]={
            // Keyboard: ID 1, 232 bits indexed by usage (including modifiers).
            5,1,9,6,0xa1,1,0x85,1,5,7,0x19,0,0x29,0xe7,
            0x15,0,0x25,1,0x75,1,0x95,0xe8,0x81,2,0xc0,
            // Consumer control: ID 2, one little-endian selector.
            5,12,9,1,0xa1,1,0x85,2,0x19,0,0x2a,0x2a,2,
            0x15,0,0x26,0x2a,2,0x75,16,0x95,1,0x81,0,0xc0
        };
        *out=IOBufferMemoryDescriptor::withBytes(descriptor,sizeof descriptor,kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
};
OSDefineMetaClassAndStructors(FLMHKeyboard, IOHIDDevice)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHKeyboard, "0.1.0", nullptr, nullptr)
}
