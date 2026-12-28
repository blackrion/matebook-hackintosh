// SPDX-License-Identifier: MIT
#pragma once
#include "Board.hpp"
#include "CallbackHarness.hpp"
#include "../XeFramebuffer/core/Callbacks.hpp"
#include <IOKit/graphics/IOGraphicsTypes.h>

static void modes() {
    static_assert(sizeof(Scanout::formats)==67);
    GOP g{};
    g.h=(3249u<<16)|2879;
    g.size=(1919u<<16)|2879;
    g.ddi=0x8a100006;
    g.misc=0x20;
    for (unsigned id : {1u,2u}) {
        for (unsigned depth : {1u,0u}) {
            Scanout mode{id,depth};
            assert(mode.valid() && mode.hz()==120/id);
            IODetailedTimingInformationV2 t{};
            mode.timing(t);
            assert(t.pixelClock==798720000 && t.minPixelClock==t.maxPixelClock);
            assert(t.horizontalActive==2880 && t.verticalActive==1920);
            assert(t.horizontalSyncOffset==156 && t.horizontalSyncPulseWidth==32);
            assert(t.verticalSyncOffset==24 && t.verticalSyncPulseWidth==6);
            assert((2880+t.horizontalBlanking)*(1920+t.verticalBlanking)*mode.hz()==t.pixelClock);
            assert(mode.bits()==(depth?10:8));
            assert(mode.mask(0)==(depth?1023u:0xff0000u) && mode.mask(2)==(depth?0x3ff00000u:255u));
            assert(strlen(Scanout::formats+33*depth)==32);
            g.v=((2048*id-1)<<16)|1919;
            g.ctl=0x80000000u|(depth?0x02100000u:0x04000000u);
            g.stride=180;
            assert(g.linear()==(id==1));
            assert(g.native(mode) && !g.native({id,1-depth}) && !g.native({3-id,depth}));
        }
    }
    assert((!Scanout{0,0}.valid() && !Scanout{3,1}.valid() && !Scanout{1,2}.valid()));
    Sim hw;
    Transaction tx(hw.io(),nullptr,nullptr);
    VBlank irq;
    VBlankCallback<CallbackTarget> callback;
    CallbackLock gate;
    CallbackTarget target;
    auto token=callback.install([](CallbackTarget *n,void *) { ++n->calls; },&target,nullptr);
    assert(token);
    auto pulse=[&](unsigned frame,uint64_t ns) {
        hw.regs[0x44200]=1<<16;
        hw.regs[0x44408]=1;
        hw.regs[0x70040]=frame;
        auto before=irq.count();
        assert(irq.handle(hw.io(),tx,1<<16,ns)==Panel::Result::Idle);
        if (irq.count()!=before) { std::lock_guard<CallbackLock> guard(gate); callback.deliver(gate,token); }
    };
    for (unsigned i=1;i<=120;i++) pulse(i,i*1000000000ull/120);
    pulse(120,1000000001);
    assert(target.calls==120 && irq.count()==120);
    using Power=DisplayPower;
    Power::Link link{&g,[](void *ctx,Power::Step step,PowerImage &image) {
        if (step==Power::Save) image.generation=1;
        if (step==Power::Restore) assert(image.color.gamma[0]==0x3ff00000);
        if (step==Power::FreshLatch) {
            if (!static_cast<GOP *>(ctx)->native()) return false;
            ++image.generation;
        }
        return true;
    }};
    uint16_t gamma[3072]={65535};
    assert(!tx.power.updateGamma(gamma));
    assert(tx.power.setPowerState(Power::Blank,link) && tx.power.updateGamma(gamma));
    assert(tx.power.setPowerState(Power::Sleep,link));
    assert(!tx.power.setPowerState(Power::On,link) && !tx.power.running());
    g.ctl=0x82100000;
    g.v=(2047u<<16)|1919;
    assert(tx.power.setPowerState(Power::On,link) && tx.power.running());
    irq.rebase();
    pulse(0,2000000000);
    assert(target.calls==121 && callback.remove(token));
    puts("EDO142: 2 timings x 2 depths, 120 IRQ callbacks, gamma and wake readback passed");
}
