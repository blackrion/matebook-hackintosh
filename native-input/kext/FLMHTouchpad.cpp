// SPDX-License-Identifier: MIT
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include "../core/HidOverI2C.hpp"

#ifndef FLMH_INPUT_ALLOW_START
#define FLMH_INPUT_ALLOW_START 0
#endif
static_assert(FLMH_INPUT_ALLOW_START==0, "Stage 4a is offline only");

class FLMHLpss : public IOService {
    OSDeclareDefaultStructors(FLMHLpss)
public:
    bool start(IOService *) override { return false; }
    // Future owner must validate TPDX before publishing the PNP0C50 name.
    flmh::HidOverI2C *transport = nullptr;
};
OSDefineMetaClassAndStructors(FLMHLpss, IOService)

// The requested Tahoe kernel ABI marks the base deprecated in favor of DriverKit.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class FLMHTouchpad : public IOHIDDevice {
#pragma clang diagnostic pop
    OSDeclareDefaultStructors(FLMHTouchpad)
public:
    bool start(IOService *) override { return false; }
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(10182,32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(480,32); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out=nullptr;
        auto *owner=OSDynamicCast(FLMHLpss,getProvider());
        if (!owner || !owner->transport) return kIOReturnNotReady;
        auto *data=owner->transport->descriptor();
        if (!data) return kIOReturnNotReady;
        *out=IOBufferMemoryDescriptor::withBytes(data,665,kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
};
OSDefineMetaClassAndStructors(FLMHTouchpad, IOHIDDevice)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHTouchpad, "0.1.0", nullptr, nullptr)
}
