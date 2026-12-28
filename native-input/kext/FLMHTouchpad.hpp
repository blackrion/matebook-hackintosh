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
    // Feature calls can arrive outside the LPSS work loop. Publish immutable
    // snapshots on the timer, never allocate registry objects per report.
    unsigned sets=0,gets=0,lastID=0,sent=0,failed=0;
    unsigned nonempty=0,lastMeta=0;
    const flmh::HidOverI2C::InputStats *input=nullptr;
    const flmh::MtAdapter *adapter=nullptr;
    bool dirty=false;
    void featureDone(unsigned &counter,uint8_t id) {
        __atomic_add_fetch(&counter,1,__ATOMIC_RELAXED);
        __atomic_store_n(&lastID,unsigned(id),__ATOMIC_RELAXED);
        __atomic_store_n(&dirty,true,__ATOMIC_RELEASE);
    }
    void stats(bool force=false) {
        if (!__atomic_exchange_n(&dirty,false,__ATOMIC_ACQUIRE) && !force) return;
        auto *d=OSDictionary::withCapacity(14);
        if (!d) return;
        auto add=[&](const char *key,unsigned value) {
            if (auto *n=OSNumber::withNumber(value,32)) {
                d->setObject(key,n);
                n->release();
            }
        };
        add("feature_set_count",__atomic_load_n(&sets,__ATOMIC_RELAXED));
        add("feature_get_count",__atomic_load_n(&gets,__ATOMIC_RELAXED));
        add("last_feature_id",__atomic_load_n(&lastID,__ATOMIC_RELAXED));
        add("input_frames_sent",sent);
        add("input_frames_failed",failed);
        add("nonempty_frames",__atomic_load_n(&nonempty,__ATOMIC_RELAXED));
        add("last_mt2_meta",__atomic_load_n(&lastMeta,__ATOMIC_RELAXED));
        if (adapter) {
            add("typing_suppressed_frames",adapter->typingOnlyFrames);
            add("lift_tails",adapter->liftTails);
            add("timeout_releases",adapter->timeoutReleases);
        }
        if (input) {
            add("decode_fail_frames",__atomic_load_n(&input->decodeFailures,__ATOMIC_RELAXED));
            add("raw_active_frames",__atomic_load_n(&input->rawActive,__ATOMIC_RELAXED));
            add("last_raw_flags",__atomic_load_n(&input->rawFlags,__ATOMIC_RELAXED));
            add("last_contact_xy",__atomic_load_n(&input->contactXY,__ATOMIC_RELAXED));
        }
        setProperty("FLMHStats",d);
        d->release();
    }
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
        featureDone(gets,uint8_t(options));
        return kIOReturnSuccess;
    }
    IOReturn setReport(IOMemoryDescriptor *buf,IOHIDReportType type,IOOptionBits options) override {
        if (type!=kIOHIDReportTypeFeature || uint8_t(options)!=1) return kIOReturnUnsupported;
        uint8_t query[2];
        if (!buf || buf->getLength()!=2 || buf->readBytes(0,query,2)!=2 || query[0]!=1)
            return kIOReturnBadArgument;
        if (!features.select(query[1])) return kIOReturnUnsupported;
        featureDone(sets,query[1]);
        return kIOReturnSuccess;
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
