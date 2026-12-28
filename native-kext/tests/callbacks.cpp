// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/Stamp.hpp"
#include "../XeFramebuffer/core/Callbacks.hpp"
#include "CallbackHarness.hpp"
#include "../XeGraphics/core/Breadcrumb.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include "FamilyOpen.hpp"

static void reentrantCallbacks() {
    struct State {
        CallbackLock gate;
        xe::VBlankCallback<CallbackTarget> slot;
        CallbackTarget target;
        uintptr_t id=0;
        bool entered=false, removed=false, returned=false;
    } s;
    s.id=s.slot.install([](CallbackTarget *target,void *p) {
        auto &state=*static_cast<State *>(p);
        std::lock_guard<CallbackLock> lock(state.gate);
        assert(target->refs==2 && state.slot.flight.busy());
        assert(state.slot.remove(state.id));
        state.slot.flight.drain(state.gate); // never sleep on our own delivery
        ++target->calls;
    },&s.target,&s);
    {
        std::lock_guard<CallbackLock> lock(s.gate);
        s.slot.deliver(s.gate,s.id);
        assert(s.target.refs==1 && s.target.calls==1 && !s.slot.flight.busy());
    }
    s.id=s.slot.install([](CallbackTarget *target,void *p) {
        auto &state=*static_cast<State *>(p);
        std::lock_guard<CallbackLock> lock(state.gate);
        state.entered=true;
        state.gate.wake(nullptr);
        while (!state.removed) state.gate.sleep(nullptr);
        assert(target->refs==2);
        state.returned=true;
    },&s.target,&s);
    std::thread irq([&] {
        std::lock_guard<CallbackLock> lock(s.gate);
        s.slot.deliver(s.gate,s.id);
    });
    {
        std::lock_guard<CallbackLock> lock(s.gate);
        while (!s.entered) s.gate.sleep(nullptr);
        s.slot.clear();
        s.removed=true;
        s.gate.wake(nullptr);
        s.slot.flight.drain(s.gate);
        assert(s.returned && s.target.refs==1 && !s.slot.flight.busy());
    }
    irq.join();

    xe::FirstTouch once;
    std::atomic<unsigned> logs{0};
    auto touch=[&] { for (unsigned i=0;i<10000;++i) if (once.take()) ++logs; };
    std::thread other(touch);
    touch();
    other.join();
    assert(logs==1);
}

int main() {
    family_open::Open{}.run();
    reentrantCallbacks();
    xe::Stamp stamp;
    assert(!stamp.advance(1));
    stamp.start(0xfffffffe);
    assert(stamp.advance(0xffffffff) && stamp.advance(0) && !stamp.advance(0));
    assert(!stamp.advance(0xffffffff) && !stamp.advance(0x80000000));
    stamp.stop();
    assert(!stamp.advance(1));

    CallbackLock gate;
    std::lock_guard<CallbackLock> guard(gate);
    xe::VBlankCallback<CallbackTarget> cb;
    CallbackTarget target;
    auto &count=target.calls;
    unsigned step = 2;
    auto proc = [](CallbackTarget *p, void *r) { p->calls += *static_cast<unsigned *>(r); };
    assert(!cb.install(nullptr, &target, &step));
    auto id = cb.install(proc, &target, &step);
    assert(id && !cb.install(proc, &target, &step));
    cb.deliver(gate,id);
    assert(cb.enable(id, false));
    cb.deliver(gate,id);
    assert(count == 2 && cb.enable(id, true));
    cb.deliver(gate,id);
    assert(cb.remove(id) && !cb.remove(id));
    cb.deliver(gate,id);
    assert(count == 4 && cb.install(proc, &target, &step) != id && !cb.enable(id, false));
    cb.deliver(gate,id); // stale snapshot after replacement
    cb.clear();
    cb.deliver(gate,id);
    assert(count == 4);

    xe::Control ctrl;
    unsigned char data[221];
    memset(data, 0xcc, sizeof(data));
    unsigned long size = sizeof(data);
    assert(ctrl.query(1,0,data,&size) == ctrl.Offline);
    ctrl.setOnline(true);
    assert(ctrl.query(2,0,data,&size) == ctrl.Unsupported);
    assert(ctrl.query(1,1,data,&size) == ctrl.Invalid);
    assert(ctrl.query(1,0,nullptr,&size) == ctrl.Invalid);
    assert(ctrl.query(1,0,data,nullptr) == ctrl.Invalid);
    size = 43;
    assert(ctrl.query(1,0,data,&size) == ctrl.Invalid && data[0] == 0xcc);
    size = sizeof(data);
    assert(ctrl.query(1,0,data,&size) == ctrl.Success && size == 44);
    assert(!strcmp(reinterpret_cast<char *>(data+4),"XeFramebuffer"));
    assert(data[36] == 0x86 && data[37] == 0x80 && data[40] == 1 && data[44] == 0xcc);
    assert(ctrl.query(0x980,0,data,&size) == ctrl.Invalid);
    size = sizeof(data);
    assert(ctrl.query(0x980,0,data,&size) == ctrl.Success && size == 220);
    assert(data[40] == 2 && data[44] == 3 && data[48] == 1 && data[220] == 0xcc);
    uint32_t port[4]={1,42,42,42};
    size=11;
    assert(ctrl.query(0x925,4,port,&size,port)==ctrl.Invalid && port[1]==42);
    size=16;
    assert(ctrl.query(0x925,3,port,&size,port)==ctrl.Invalid);
    assert(ctrl.query(0x925,4,port,&size)==ctrl.Invalid);
    port[0]=2;
    assert(ctrl.query(0x925,4,port,&size,port)==ctrl.Unsupported && port[2]==42);
    port[0]=1;
    assert(ctrl.query(0x925,12,port,&size,port)==ctrl.Success && size==12);
    assert(port[0]==1 && !port[1] && port[2]==1 && port[3]==42);
    assert(ctrl.query(0x941,4,port,&size,port)==ctrl.Invalid && port[3]==42);
    size=16;
    assert(ctrl.query(0x941,4,port,&size,port)==ctrl.Success && size==16);
    assert(port[0]==1 && !port[1] && port[2]==0x0101001a && port[3]==13);
    assert(ctrl.query(0x921,4,port,&size,port)==ctrl.Unsupported);
    ctrl.setOnline(false);
    assert(ctrl.query(0x925,4,port,&size,port)==ctrl.Offline);
    assert(ctrl.query(0x980,0,data,&size) == ctrl.Offline);
    puts("Stamp wrap, VBlank cancellation and AGDC bounds passed");
}
