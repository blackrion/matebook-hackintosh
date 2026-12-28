// SPDX-License-Identifier: MIT
#pragma once
#ifdef KERNEL
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include "../hw/MeteorLake.hpp"
#include <mach/mach_time.h>
#else
#include "../tests/Kit.hpp"
#endif

#include "../core/Mt2Report.hpp"
#include "../core/Mt2Hid.hpp"
#include "../core/MtFeatures.hpp"

#ifndef FLMH_INPUT_ALLOW_START
#define FLMH_INPUT_ALLOW_START 0
#endif
static_assert(FLMH_INPUT_ALLOW_START==0 || FLMH_INPUT_ALLOW_START==1);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class FLMHTouchpad : public IOHIDDevice {
#pragma clang diagnostic pop
    OSDeclareDefaultStructors(FLMHTouchpad)
public:
    bool start(IOService *provider) override {
        return FLMH_INPUT_ALLOW_START && verified && IOHIDDevice::start(provider);
    }
    bool verified=false;
#if FLMH_INPUT_ALLOW_START
    flmh::MtFeatures features;
    using IOHIDDevice::getReport;
    using IOHIDDevice::setReport;
    IOReturn getReport(IOMemoryDescriptor *buf,IOHIDReportType type,IOOptionBits options) override {
        if (type!=kIOHIDReportTypeFeature) return kIOReturnUnsupported;
        auto reply=features.get(uint8_t(options));
        if (!reply.size) return kIOReturnUnsupported;
        if (!buf || buf->getLength()<reply.size) return kIOReturnBadArgument;
        auto *buffer=OSDynamicCast(IOBufferMemoryDescriptor,buf);
        if (!buffer && buf->getLength()!=reply.size) return kIOReturnBadArgument;
        if (buf->writeBytes(0,reply.bytes,reply.size)!=reply.size) return kIOReturnError;
        if (buffer) buffer->setLength(reply.size);
        return kIOReturnSuccess;
    }
    IOReturn setReport(IOMemoryDescriptor *buf,IOHIDReportType type,IOOptionBits options) override {
        if (type!=kIOHIDReportTypeFeature || uint8_t(options)!=1) return kIOReturnUnsupported;
        uint8_t query[2];
        if (!buf || buf->getLength()!=2 || buf->readBytes(0,query,2)!=2 || query[0]!=1)
            return kIOReturnBadArgument;
        return features.select(query[1]) ? kIOReturnSuccess : kIOReturnUnsupported;
    }
#endif
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(1452,32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(641,32); }
    OSNumber *newVersionNumber() const override { return OSNumber::withNumber(2052,32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(339738624,32); }
    OSNumber *newReportIntervalNumber() const override { return OSNumber::withNumber(8000,32); }
    OSString *newProductString() const override { return OSString::withCString("Magic Trackpad 2"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Apple Inc."); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out || !verified) return kIOReturnBadArgument;
        *out=IOBufferMemoryDescriptor::withBytes(flmh::mt2Descriptor,sizeof flmh::mt2Descriptor,kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
};
