// SPDX-License-Identifier: MIT
#include "../abi/25G342/Diagnostics.hpp"
#include "FLMHTouchpad.hpp"

#include "../core/InputBuffer.hpp"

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
    flmh::InputBuffer<sizeof(flmh::Mt2Report::bytes)> buffer;
    bool deliveredButton=false;
    unsigned statsTicks=0;
    bool inputChanged=false;
    bool submit(const uint8_t *data,unsigned size) {
        const bool ok=buffer.submit(child,data,size);
        inputChanged=true;
        if (ok) ++child->sent;
        else ++child->failed;
        return ok;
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
        if (!self->submit(frame.bytes,frame.size)) return false;
        const auto *h=frame.bytes;
        if (h[16] && (h[23]==3 || h[23]==4)) { // adapter emits touches before lifts
            __atomic_add_fetch(&self->child->nonempty,1,__ATOMIC_RELAXED);
            const unsigned meta=unsigned(h[16])|(unsigned(h[22])<<8)|
                                (unsigned(h[23])<<16)|(unsigned(h[24])<<24);
            __atomic_store_n(&self->child->lastMeta,meta,__ATOMIC_RELAXED);
        }
        return true;
    }
    flmh::Mt2Encoder encoder{{this,report}};
    bool publish() {
        if (!buffer.prepare()) return fail("input buffer");
        auto *device=new FLMHTouchpad;
        if (!device) return fail("allocate HID");
        if (!device->init() || !device->attach(this)) {
            device->release();
            return fail("HID init/attach");
        }
        device->verified=true;
        if (!device->start(this)) {
            device->detach(this);
            device->release();
            return fail("HID start");
        }
        child=device;
        child->input=&session->hid.input;
        child->adapter=&session->events;
        child->stats(true);
        child->registerService();
        FLMH_LOG("FLMHTouchpad: streaming, HID registered\n");
        return true;
    }
#include "LpssDiagnostics.inc"
    bool wake() {
        failure="";
        controllerReady=pinReady=attempted=false;
        probe={};
        uint8_t offset=0;
        const bool hasPM=pci->findPCICapability(1,&offset) && offset>=0x40 && offset<=0xf8;
        const auto reg=uint8_t(offset+4);
        pmcsrBefore=hasPM ? pci->configRead16(reg) : 0xffff;
        if (pmcsrBefore!=0xffff) {
            if (pmcsrBefore&3) {
                // PME_Status is W1C. Preserve PME_Enable and the other controls.
                pci->configWrite16(reg,uint16_t(pmcsrBefore&~0x8003u));
                // Wait for observed D0 before enabling memory decode. Longer
                // transitions fall back to the bounded work-loop retry.
                for (unsigned i=0;i<4;++i) {
                    IOSleep(10);
                    pmcsr=pci->configRead16(reg);
                    if (!(pmcsr&3) || pmcsr==0xffff) break;
                }
                if (pmcsr&3) {
                    pciCommand=pci->configRead16(uint8_t(4));
                    return fail("PCI memory/D0");
                }
            }
            pci->setMemoryEnable(true);
        }
        pciCommand=pci->configRead16(uint8_t(4));
        pmcsr=pmcsrBefore!=0xffff ? pci->configRead16(reg) : 0xffff;
        if (pciCommand==0xffff || !(pciCommand&2) || pmcsr==0xffff || (pmcsr&3))
            return fail("PCI memory/D0");
        if (child) child->features.reset();
        auto &pin=resolved;
        auto io=regs(bar);
        if (!flmh::MeteorLake::controller(io,bar->getPhysicalAddress(),bar->getLength(),probe))
            return fail("I2C0 controller");
        controllerReady=true;
        if (!flmh::MeteorLake::resolve(regs(community),community->getPhysicalAddress(),
                                       community->getLength(),pin)) return fail("GPIO73 resolve");
        pinReady=true;
        dwBefore=pin.io.read(pin.io.context,pin.padCfg0);
        hostBefore=pin.io.read(pin.io.context,pin.hostsw);
        enableBefore=pin.io.read(pin.io.context,pin.enable);
        if (!session) session=new flmh::InputSession(pin,io,encoder.sink());
        else session->gpio=flmh::GpioInt73(pin);
        if (!session) return fail("allocate session");
        session->events.bindTyping(typing);
        session->hid.clearDiagnostics();
        session->bus.clearDiagnostics();
        attempted=true;
        if (!session->power.setPowerState(true,now()))
            return fail(!session->gpio.wasPrepared() ? "GPIO prepare" :
                        session->hid.state()==flmh::HidOverI2C::State::resetting ? "GPIO arm" : "HID wake");
        session->power.resetIssued(now());
        snapshot("waiting_reset");
        FLMH_LOG("FLMHTouchpad: waiting for RESET IRQ\n");
        irq->enable();
        timer->setTimeoutMS(50);
        return true;
    }
    void sleepPad() {
        irq->disable();
        timer->cancelTimeout();
        typing.clear();
        if (session) {
            session->power.setPowerState(false,now());
            if (session->bus.lastResult()==flmh::Result::offline) controllerReady=false;
            snapshot(session->power.state()==State::off ? "off" : "sleep_fault");
        }
        if (child) child->stats(true);
    }
    void retryLater() {
        irq->disable();
        online=false;
        FLMH_LOG("FLMHTouchpad: recovery attempt=%u state=%u\n",retries,
                 session ? unsigned(session->power.state()) : 0);
        recovering=retries<3;
        if (recovering) timer->setTimeoutMS(50u<<retries++);
        else timer->cancelTimeout();
        if (child) child->stats(true);
        snapshot(recovering ? "retry" : "fault");
    }
    static void interrupted(OSObject *target,IOInterruptEventSource *,int) {
        auto *self=static_cast<FLMHLpss *>(target);
        if (!self->online || !self->session) return;
        ++self->irqTotal;
        self->servicePad();
    }
    void servicePad() {
        auto &power=session->power;
        const auto before=power.state();
        power.interrupt(8,now());
        if (before==State::streaming) inputChanged=true; // include decode failures
        if (power.state()==State::fault) {
            if (session->bus.lastResult()==flmh::Result::offline) controllerReady=false;
            failure="IRQ";
            retryLater();
        } else if (before==State::resetting && power.state()==State::streaming) {
            if (!child && !publish()) {
                online=false;
                snapshot("fault");
                sleepPad();
            } else snapshot("streaming");
        }
    }
    static void tick(OSObject *target,IOTimerEventSource *) {
        auto *self=static_cast<FLMHLpss *>(target);
        if (self->recovering) {
            self->recovering=false;
            self->online=self->wake();
            if (!self->online) self->retryLater();
        } else if (self->online && self->session) {
            auto &power=self->session->power;
            const bool waiting=power.state()==State::resetting;
            // An already-latched level may predate parent IRQ enable. Service
            // only our enabled pin, through the same serialized claim path.
            if (waiting && self->session->gpio.pending(8)) {
                ++self->resetChecks;
                self->servicePad();
                if (!self->online) return;
            }
            if (self->child) {
                const bool due=++self->statsTicks>=20;
                self->child->stats(due && self->inputChanged);
                if (due) {
                    self->statsTicks=0;
                    self->inputChanged=false;
                }
            }
            if (!power.timer(now())) {
                self->failure=waiting ? "RESET timeout" : "report expiry";
                self->retryLater();
            } else self->timer->setTimeoutMS(50);
        }
    }
    bool fail(const char *step) {
        FLMH_LOG("FLMHTouchpad: failed %s\n",step);
        failure=step;
        return false;
    }
    bool acquire() {
        if (!pci || pci->getDeviceNumber()!=0x15 || pci->getFunctionNumber()!=0 ||
            !pci->open(this)) return fail("PCI 15.0/open");
        memory=pci->setMemoryEnable(true);
        bar=pci->mapDeviceMemoryWithRegister(0x10);
        if (!bar || bar->getLength()!=4096) return fail("I2C0 BAR0 mapping");
        auto *match=nameMatching("INTC1083");
        if (!match) return fail("INTC1083 matching");
        port=waitForMatchingService(match,5ULL * 1000000000ULL);
        match->release();
        if (!port) return fail("INTC1083 timeout 5s");
        if (port->getClient() || !port->open(this)) return fail("INTC1083 occupied/open");
        community=port->mapDeviceMemoryWithIndex(0);
        if (!community || community->getPhysicalAddress()!=flmh::MeteorLake::community ||
            community->getLength()!=flmh::MeteorLake::size) return fail("GPIO window");
        loop=IOWorkLoop::workLoop();
        irq=IOInterruptEventSource::interruptEventSource(this,interrupted,port,0);
        timer=IOTimerEventSource::timerEventSource(this,tick);
        if (!loop || !irq || !timer || loop->addEventSource(irq)) return fail("workloop/IRQ source");
        irqAdded=true;
        if (loop->addEventSource(timer)) return fail("timer source");
        timerAdded=true;
        PMinit();
        pm=true;
        pci->joinPMtree(this);
        static IOPMPowerState states[]={
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        return registerPowerDriver(this,states,2)==kIOReturnSuccess || fail("registerPowerDriver");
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
        buffer.clear();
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
        if (!IOService::start(provider)) return fail("IOService start");
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        pci=OSDynamicCast(IOPCIDevice,provider);
#pragma clang diagnostic pop
        if (acquire()) {
            registerService();
            FLMH_LOG("FLMHTouchpad: PCI 15.0 + INTC1083 acquired, PM ready\n");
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
#ifdef KERNEL
#include "../abi/25G342/Module.hpp"
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHTouchpad, "0.1.0", moduleStart, moduleStop)
}
#endif
