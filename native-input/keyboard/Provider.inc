// SPDX-License-Identifier: MIT
#include "../abi/25G342/Diagnostics.hpp"
class FLMHSet1Provider : public IOService {
    OSDeclareDefaultStructors(FLMHSet1Provider)
#if FLMH_KBD_ALLOW_START
    FLMHKeyboard *child=nullptr;
    IOWorkLoop *loop=nullptr;
    IOInterruptEventSource *irq=nullptr;
    IOTimerEventSource *timer=nullptr;
    bool irqAdded=false,timerAdded=false,pm=false,online=false;
    unsigned retries=0,ticks=0;
    void snapshot() { child->snapshot(keys.lastE0(),controller.ledCount()); }
    uint8_t applied=0,ledAttempts=0,ledDelay=0;
    flmh::Set1 keys{{this,report,press,unknown}};
    flmh::I8042<KeyboardPorts> controller{keys};

    static bool report(void *ctx,const uint8_t *bytes,unsigned size) {
        return FLMHKeyboard::report(static_cast<FLMHSet1Provider *>(ctx)->child,bytes,size);
    }
    static void unknown(void *ctx,uint32_t raw) {
        static_cast<FLMHSet1Provider *>(ctx)->child->recordUnknown(raw);
    }
    static void press(void *ctx,uint64_t us) {
        FLMHKeyboard::press(static_cast<FLMHSet1Provider *>(ctx)->child,us);
    }
    static bool resources(IOService *port) {
#ifdef KERNEL
        if (strcmp(port->getName(),"PS2K") || port->getDeviceMemoryCount()!=2) return false;
        for (unsigned i=0;i<2;i++) {
            auto *mem=port->getDeviceMemoryWithIndex(i);
            if (!mem || mem->getPhysicalAddress()!=0x60+4*i || mem->getLength()!=1) return false;
        }
        auto *spec=OSDynamicCast(OSArray,port->getProperty("IOInterruptSpecifiers"));
        if (!spec || spec->getCount()!=1) return false;
        auto *irq=OSDynamicCast(OSData,spec->getObject(0));
        uint64_t line=1;
        return irq && irq->isEqualTo(&line,sizeof line);
#else
        return port->ps2;
#endif
    }
    void suspend() {
        online=false;
        irq->disable();
        timer->cancelTimeout();
        controller.sleep();
    }
    void recover() {
        ++child->recoveries;
        child->dirty=true;
        suspend();
        if (retries<4) timer->setTimeoutMS(50u<<retries++);
    }
    void resume() {
        child->dirty=true;
        child->refreshPad();
        ledAttempts=ledDelay=0;
        const auto syncs=controller.ledCount();
        applied=child->leds();
        if (!controller.wake(applied)) return recover();
        if (controller.ledCount()==syncs) applied=0xff;
        online=true;
        irq->enable();
        if (!controller.interrupt(0)) {
            fail("initial IRQ drain");
            return recover();
        }
        FLMH_LOG("FLMHKeyboard: IRQ1 online\n");
        timer->setTimeoutMS(25);
    }
    static void interrupted(OSObject *target,IOInterruptEventSource *,int count) {
        auto *self=static_cast<FLMHSet1Provider *>(target);
        if (!self->online) return;
        self->child->dirty=true;
        if (count>0) self->child->irqCount+=unsigned(count);
        if (count<=0 || !self->controller.interrupt(unsigned(count))) self->recover();
    }
    static void tick(OSObject *target,IOTimerEventSource *) {
        auto *self=static_cast<FLMHSet1Provider *>(target);
        if (!self->powered) return;
        if (!self->online) {
            self->resume();
            self->snapshot();
            return;
        }
        self->controller.tick();
        auto desired=self->child->leds();
        if (desired!=self->applied && self->ledDelay) --self->ledDelay;
        else if (desired!=self->applied) {
            if (self->controller.leds(desired)) {
                self->applied=desired;
                self->ledAttempts=0;
            } else {
                // A missing ACK leaves the physical state unknown. Back off
                // without disabling IRQ1 on ECs lacking LED support.
                self->applied=0xff;
                if (self->ledAttempts<6) ++self->ledAttempts;
                self->ledDelay=uint8_t(1u<<self->ledAttempts);
            }
            self->child->dirty=true;
        }
        if (++self->ticks==40) {
            self->ticks=0;
            self->child->refreshPad();
            self->snapshot();
        }
        self->retries=0;
        self->timer->setTimeoutMS(25);
    }
    bool powered=false;
    static IOReturn transition(OSObject *target,void *on,void *,void *,void *) {
        auto *self=static_cast<FLMHSet1Provider *>(target);
        self->powered=on!=nullptr;
        if (!on) self->suspend();
        else if (!self->online) {
            self->retries=0;
            self->resume();
        }
        self->snapshot();
        return IOPMAckImplied;
    }
    static bool fail(const char *step) {
        FLMH_LOG("FLMHKeyboard: failed %s\n",step);
        (void)step;
        return false;
    }
    bool acquire(IOService *port) {
        loop=IOWorkLoop::workLoop();
        irq=IOInterruptEventSource::interruptEventSource(this,interrupted,port,0);
        timer=IOTimerEventSource::timerEventSource(this,tick);
        if (!loop || !irq || !timer || loop->addEventSource(irq)) return fail("workloop/IRQ source");
        irqAdded=true;
        if (loop->addEventSource(timer)) return fail("timer source");
        timerAdded=true;
        auto *device=new FLMHKeyboard;
        if (!device) return fail("allocate HID");
        if (!device->init() || !device->attach(this)) {
            device->release();
            return fail("HID init/attach");
        }
        if (!device->start(this)) {
            device->detach(this);
            device->release();
            return fail("HID start");
        }
        child=device;
        snapshot();
        child->registerService();
        PMinit();
        pm=true;
        port->joinPMtree(this);
        static IOPMPowerState states[]={
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        return registerPowerDriver(this,states,2)==kIOReturnSuccess || fail("registerPowerDriver");
    }
    void shutdown(IOService *port) {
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
        if (port->isOpen(this)) port->close(this);
    }
public:
    bool start(IOService *port) override {
        if (!IOService::start(port)) return fail("IOService start");
        if (!resources(port)) fail("PS2K ports/IRQ1");
        else if (port->getClient() && port->getClient()!=this) fail("PS2K occupied");
        else if (!port->open(this)) fail("PS2K open");
        else if (acquire(port)) {
            FLMH_LOG("FLMHKeyboard: PS2K HID registered, PM ready\n");
            return true;
        }
        shutdown(port);
        IOService::stop(port);
        return false;
    }
    void stop(IOService *port) override {
        shutdown(port);
        IOService::stop(port);
    }
    IOReturn setPowerState(unsigned long ordinal,IOService *) override {
        if (loop && ordinal<=1) loop->runAction(transition,this,ordinal ? this : nullptr);
        return IOPMAckImplied;
    }
#else
public:
    bool start(IOService *) override { return false; }
#endif
};
OSDefineMetaClassAndStructors(FLMHSet1Provider, IOService)
