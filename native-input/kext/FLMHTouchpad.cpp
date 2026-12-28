// SPDX-License-Identifier: MIT
#ifdef KERNEL
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSNumber.h>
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
OSDefineMetaClassAndStructors(FLMHTouchpad, IOHIDDevice)

class FLMHLpss : public IOService {
    OSDeclareDefaultStructors(FLMHLpss)
#if FLMH_INPUT_ALLOW_START
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    IOPCIDevice *pci=nullptr;
#pragma clang diagnostic pop
    IOService *port=nullptr;
    IOMemoryMap *bar=nullptr,*community=nullptr;
    IOWorkLoop *loop=nullptr;
    IOInterruptEventSource *irq=nullptr;
    IOTimerEventSource *timer=nullptr;
    FLMHTouchpad *child=nullptr;
    flmh::Typing typing;
    flmh::InputSession *session=nullptr;
    bool memory=false,pm=false,online=false,recovering=false,irqAdded=false,timerAdded=false;
    unsigned retries=0;
    using State=flmh::TouchpadPower::State;
    static uint64_t now() { return mach_absolute_time()/1000; }
    static flmh::Registers regs(IOMemoryMap *map) {
#ifndef KERNEL
        return map->hooks;
#else
        return {reinterpret_cast<void *>(map->getVirtualAddress()),
            [](void *p,unsigned r)->uint32_t { return static_cast<volatile uint32_t *>(p)[r/4]; },
            [](void *p,unsigned r,uint32_t v){ static_cast<volatile uint32_t *>(p)[r/4]=v; },
            [](void *){ IODelay(1); }};
#endif
    }
    bool deliveredButton=false;
    bool submit(const uint8_t *data,unsigned size) {
        auto *buf=IOBufferMemoryDescriptor::withBytes(data,size,kIODirectionNone);
        if (!buf) return false;
        auto result=child->handleReport(buf,kIOHIDReportTypeInput);
        buf->release();
        return result==kIOReturnSuccess;
    }
    static bool report(void *ctx,const flmh::Mt2Report &frame) {
        auto *self=static_cast<FLMHLpss *>(ctx);
        if (!self->child) return false;
        // Two HID calls cannot commit atomically. Track a delivered edge even
        // if the path fails, so fault cleanup can undo it without replay.
        if (self->deliveredButton!=frame.mouse[1]) {
            if (!self->submit(frame.mouse,sizeof frame.mouse)) return false;
            self->deliveredButton=frame.mouse[1];
        }
        return self->submit(frame.bytes,frame.size);
    }
    flmh::Mt2Encoder encoder{{this,report}};
    bool publish() {
        auto *device=new FLMHTouchpad;
        if (!device) return false;
        if (!device->init() || !device->attach(this)) {
            device->release();
            return false;
        }
        device->verified=true;
        if (!device->start(this)) {
            device->detach(this);
            device->release();
            return false;
        }
        child=device;
        child->registerService();
        return true;
    }
    bool wake() {
        if (child) child->features.reset();
        flmh::Community73 pin{};
        auto io=regs(bar);
        if (!flmh::MeteorLake::controller(io,bar->getPhysicalAddress(),bar->getLength()) ||
            !flmh::MeteorLake::resolve(regs(community),community->getPhysicalAddress(),
                                       community->getLength(),pin)) return false;
        if (!session) session=new flmh::InputSession(pin,io,encoder.sink());
        else session->gpio=flmh::GpioInt73(pin);
        if (!session) return false;
        session->events.bindTyping(typing);
        if (!session->power.setPowerState(true,now())) return false;
        irq->enable();
        timer->setTimeoutMS(50);
        return true;
    }
    void sleepPad() {
        irq->disable();
        timer->cancelTimeout();
        if (session) session->power.setPowerState(false,now());
    }
    void retryLater() {
        irq->disable();
        online=false;
        recovering=retries<3;
        if (recovering) timer->setTimeoutMS(50u<<retries++);
        else timer->cancelTimeout();
    }
    static void interrupted(OSObject *target,IOInterruptEventSource *,int) {
        auto *self=static_cast<FLMHLpss *>(target);
        if (!self->online || !self->session) return;
        auto &power=self->session->power;
        if (power.interrupt(8,now()) && power.state()==State::streaming &&
            !self->child && !self->publish()) {
            self->online=false;
            self->sleepPad();
        } else if (power.state()==State::fault) self->retryLater();
    }
    static void tick(OSObject *target,IOTimerEventSource *) {
        auto *self=static_cast<FLMHLpss *>(target);
        if (self->recovering) {
            self->recovering=false;
            self->online=self->wake();
            if (!self->online) self->retryLater();
        } else if (self->online && self->session) {
            if (!self->session->power.timer(now())) self->retryLater();
            else self->timer->setTimeoutMS(50);
        }
    }
    bool acquire() {
        if (!pci || pci->getDeviceNumber()!=0x15 || pci->getFunctionNumber()!=0 ||
            !pci->open(this)) return false;
        memory=pci->setMemoryEnable(true);
        bar=pci->mapDeviceMemoryWithRegister(0x10);
        auto *match=nameMatching("INTC1083");
        if (!match) return false;
        port=copyMatchingService(match);
        match->release();
        if (!bar || bar->getLength()!=4096 || !port || port->getClient() ||
            !port->open(this)) return false;
        community=port->mapDeviceMemoryWithIndex(0);
        if (!community || community->getPhysicalAddress()!=flmh::MeteorLake::community ||
            community->getLength()!=flmh::MeteorLake::size) return false;
        loop=IOWorkLoop::workLoop();
        irq=IOInterruptEventSource::interruptEventSource(this,interrupted,port,0);
        timer=IOTimerEventSource::timerEventSource(this,tick);
        if (!loop || !irq || !timer || loop->addEventSource(irq)) return false;
        irqAdded=true;
        if (loop->addEventSource(timer)) return false;
        timerAdded=true;
        PMinit();
        pm=true;
        pci->joinPMtree(this);
        static IOPMPowerState states[]={
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        return registerPowerDriver(this,states,2)==kIOReturnSuccess;
    }
    void shutdownPad() {
        if (pm) {
            PMstop();
            loop->runAction(transition,this,nullptr);
        }
        if (irqAdded) loop->removeEventSource(irq);
        if (timerAdded) loop->removeEventSource(timer);
        OSSafeReleaseNULL(irq);
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(loop);
        if (child) {
            child->terminate(kIOServiceSynchronous);
            OSSafeReleaseNULL(child);
        }
        delete session;
        session=nullptr;
        OSSafeReleaseNULL(community);
        OSSafeReleaseNULL(bar);
        if (port && port->isOpen(this)) port->close(this);
        OSSafeReleaseNULL(port);
        if (pci && pci->isOpen(this)) {
            pci->setMemoryEnable(memory);
            pci->close(this);
        }
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        pci=OSDynamicCast(IOPCIDevice,provider);
#pragma clang diagnostic pop
        if (acquire()) {
            registerService();
            return true;
        }
        shutdownPad();
        IOService::stop(provider);
        return false;
    }
    IOReturn message(UInt32 type,IOService *sender,void *arg) override {
        if (type!=flmh::typingMessage) return IOService::message(type,sender,arg);
        if (!sender || !sender->metaCast("FLMHKeyboard")) return kIOReturnBadArgument;
        typing.press(reinterpret_cast<uintptr_t>(arg));
        return kIOReturnSuccess;
    }
    void stop(IOService *provider) override {
        shutdownPad();
        IOService::stop(provider);
    }
    IOReturn setPowerState(unsigned long ordinal,IOService *) override {
        if (loop && ordinal<=1) loop->runAction(transition,this,ordinal ? this : nullptr);
        return IOPMAckImplied;
    }
    static IOReturn transition(OSObject *target,void *on,void *,void *,void *) {
        auto *self=static_cast<FLMHLpss *>(target);
        if (!on) {
            self->recovering=self->online=false;
            self->sleepPad();
        } else if (!self->online && !self->recovering) {
            self->retries=0;
            self->online=self->wake();
            if (!self->online) self->retryLater();
        }
        return IOPMAckImplied;
    }
#else
public:
    bool start(IOService *) override { return false; }
#endif
};
OSDefineMetaClassAndStructors(FLMHLpss, IOService)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHTouchpad, "0.1.0", nullptr, nullptr)
}
