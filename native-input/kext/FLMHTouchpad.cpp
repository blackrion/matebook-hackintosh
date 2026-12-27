// SPDX-License-Identifier: MIT
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include "../core/TouchpadPower.hpp"
#include "../core/Mt2Report.hpp"
#include <mach/mach_time.h>

#ifndef FLMH_INPUT_ALLOW_START
#define FLMH_INPUT_ALLOW_START 0
#endif
static_assert(FLMH_INPUT_ALLOW_START==0 || FLMH_INPUT_ALLOW_START==1);
class IOHIDEventService;
bool emitDigitizer(void *,const flmh::Collection &);

struct InputSession {
    flmh::GpioInt73 gpio;
    flmh::LpssI2C bus;
    flmh::HidOverI2C hid;
    flmh::MtAdapter events;
    flmh::TouchpadPower power;
    InputSession(flmh::Community73 pin,flmh::Registers controller,flmh::EventSink sink)
        : gpio(pin),bus(controller),hid(bus),events(sink),
          power(gpio,hid,events) {}
};

// x86_64 25G342 absolute time ticks are nanoseconds.
static uint64_t nowUs() { return mach_absolute_time()/1000; }

class FLMHLpss : public IOService {
    OSDeclareDefaultStructors(FLMHLpss)
public:
    bool start(IOService *) override { return false; }
    // Requires a validated, exclusively owned mapping and an existing event service.
    InputSession *session=nullptr;
    bool bind(flmh::Community73,flmh::Registers,IOHIDEventService *);
    // Caller owns the encoder and its batch sink for the entire session.
    bool bindMt2(flmh::Community73,flmh::Registers,flmh::Mt2Encoder &);
private:
    bool bindSink(flmh::Community73,flmh::Registers,flmh::EventSink);
public:
    void free() override {
        if (session) session->power.setPowerState(false,nowUs());
        delete session;
        IOService::free();
    }
    bool irq(unsigned source);
    bool timeout();
};
OSDefineMetaClassAndStructors(FLMHLpss, IOService)
bool FLMHLpss::bind(flmh::Community73 pin,flmh::Registers regs,IOHIDEventService *service) {
    return service && bindSink(pin,regs,{service,emitDigitizer});
}
bool FLMHLpss::bindMt2(flmh::Community73 pin,flmh::Registers regs,flmh::Mt2Encoder &encoder) {
    return bindSink(pin,regs,encoder.sink());
}
bool FLMHLpss::bindSink(flmh::Community73 pin,flmh::Registers controller,flmh::EventSink sink) {
    if (!FLMH_INPUT_ALLOW_START || session || !sink.emit || !controller.read ||
        !controller.write || !controller.waitMicrosecond) return false;
    session=new InputSession(pin,controller,sink);
    if (!session) return false;
    if (session->power.setPowerState(true,nowUs())) return true;
    delete session;
    session=nullptr;
    return false;
}
bool FLMHLpss::irq(unsigned source) {
    return session && session->power.interrupt(source,nowUs());
}
bool FLMHLpss::timeout() {
    return session && session->power.timer(nowUs());
}

// The requested Tahoe kernel ABI marks the base deprecated in favor of DriverKit.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class FLMHTouchpad : public IOHIDDevice {
#pragma clang diagnostic pop
    OSDeclareDefaultStructors(FLMHTouchpad)
public:
    bool start(IOService *provider) override {
        auto *owner=OSDynamicCast(FLMHLpss,provider);
        return FLMH_INPUT_ALLOW_START && owner && owner->session &&
            owner->session->power.state()==flmh::TouchpadPower::State::streaming &&
            IOHIDDevice::start(provider);
    }
    IOReturn setPowerState(unsigned long ordinal,IOService *) override {
        auto *owner=OSDynamicCast(FLMHLpss,getProvider());
        if (!FLMH_INPUT_ALLOW_START || !owner || !owner->session) return kIOReturnNotReady;
        return owner->session->power.setPowerState(ordinal!=0,nowUs()) ?
            IOPMAckImplied : kIOReturnIOError;
    }
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(10182,32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(480,32); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out=nullptr;
        auto *owner=OSDynamicCast(FLMHLpss,getProvider());
        if (!owner || !owner->session) return kIOReturnNotReady;
        auto *data=owner->session->hid.descriptor();
        if (!data) return kIOReturnNotReady;
        *out=IOBufferMemoryDescriptor::withBytes(data,665,kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
};
OSDefineMetaClassAndStructors(FLMHTouchpad, IOHIDDevice)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHTouchpad, "0.1.0", nullptr, nullptr)
}
