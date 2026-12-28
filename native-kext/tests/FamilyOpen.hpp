// SPDX-License-Identifier: MIT
#pragma once
// Exercise the production adapter with stand-ins only for the KDK base,
// provider and logger. The binary gate separately checks the actual slots.
namespace family_open {
struct IOService {
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
};
struct IOPCIDevice : IOService {};
struct IOAccelDisplayMachine : IOService {
    using IOService::start;
    bool start(IOPCIDevice *pci) { return pci!=nullptr; }
};
struct Family {
    void *ctx;
    void (*mode)(void *,bool);
};
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name,base)
#pragma push_macro("XE_FIRST")
#pragma push_macro("XE_ALLOW_LIVE_HW_START")
#undef XE_FIRST
#define XE_FIRST(...) ((void)0)
#ifndef XE_ALLOW_LIVE_HW_START
#define XE_ALLOW_LIVE_HW_START 1
#endif
#include "../XeGraphics/DisplayMachine.inc"
#undef OSDeclareDefaultStructors
#undef OSDefineMetaClassAndStructors
#pragma pop_macro("XE_ALLOW_LIVE_HW_START")
#pragma pop_macro("XE_FIRST")

struct Open {
    using Sources=xe::DisplayInterrupts<CallbackTarget>;
    Sources irq;
    CallbackTarget frame,pipe,connect;
    CallbackLock panel;
    std::recursive_mutex system;
    std::mutex controller,accelerator,device;
    XeDisplayMachine machine;
    uintptr_t f=0,p=0,h=0;
    static void signal(CallbackTarget *target,void *ctx) {
        auto &s=*static_cast<Open *>(ctx);
        // On the IRQ thread neither adapter lock may span the upcall.
        assert(s.device.try_lock());
        s.device.unlock();
        assert(s.panel.gate.try_lock());
        s.panel.gate.unlock();
        assert(!s.system.try_lock() && !s.controller.try_lock());
        assert(target->refs==2);
        ++target->calls;
    }
    void edge() {
        std::thread worker([&] {
            { std::lock_guard<std::mutex> collect(device); }
            std::lock_guard<CallbackLock> guard(panel);
            irq.deliver(panel,irq.snapshot(true,false));
        });
        worker.join();
    }
    void run() {
        alignas(256) bool enabled[2]={true,true};
        // Low byte zero reproduces the old false result at 0xe306.
        assert(!(uintptr_t(enabled)&255));
        IOPCIDevice pci;
        std::lock_guard<std::recursive_mutex> server(system),open(system);
        std::lock_guard<std::mutex> fb(controller);
        {
            std::lock_guard<std::mutex> probe(accelerator);
            machine.ops={enabled,[](void *ctx,bool on){ *static_cast<bool *>(ctx)=on; }};
            assert(machine.start(&pci));
        }
        auto notification=[&](bool did) {
            { std::lock_guard<std::mutex> findVRAM(accelerator);
              std::lock_guard<CallbackLock> aperture(panel); }
            // 0x49764 unlocks before 0xe0da/0xe2b5 take the same lock.
            std::unique_lock<std::mutex> mode(accelerator,std::try_to_lock);
            assert(mode.owns_lock());
            if (!did) {
                assert(machine.displayModeWillChange() && !enabled[0]);
                return;
            }
            assert(machine.displayModeDidChange() && enabled[0]);
            {
                std::lock_guard<CallbackLock> guard(panel);
                p=irq.install(Sources::Pipe,signal,&pipe,this);
                assert(p && p!=f && !irq.snapshot(true,false).pipe);
                assert(irq.enable(p,false));
            }
            edge(); // MSI during did-change while accelerator is still held
            std::lock_guard<std::mutex> prepare(device);
        };
        notification(false);
        {
            std::lock_guard<CallbackLock> guard(panel);
            f=irq.install(Sources::Frame,signal,&frame,this);
            h=irq.install(Sources::Connect,signal,&connect,this);
            assert(f && h && !irq.install(Sources::Frame,signal,&frame,this));
        }
        edge(); // immediate MSI at 0x1a165
        notification(true);
        assert(frame.calls==2 && !pipe.calls);
        assert(irq.enable(p,true));
        edge();
        assert(frame.calls==3 && pipe.calls==1);
        assert(irq.enable(f,false)); // deferredVBLDisable
        edge();
        assert(frame.calls==3 && pipe.calls==2);
        std::lock_guard<CallbackLock> guard(panel);
        assert(irq.enable(f,true)); // updateVBL
        auto stale=irq.snapshot(true,true);
        assert(irq.remove(panel,p));
        auto next=irq.install(Sources::Pipe,signal,&pipe,this);
        assert(next && next!=p && !irq.enable(p,true) && irq.enable(next,true));
        irq.deliver(panel,{0,stale.pipe,0});
        assert(pipe.calls==2 && !irq.remove(panel,3));
        irq.close(panel);
        irq.deliver(panel,stale);
        assert(!connect.calls && frame.calls==3 && pipe.calls==2);
        assert(frame.refs==1 && pipe.refs==1);
    }
};
}
