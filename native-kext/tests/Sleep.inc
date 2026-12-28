// SPDX-License-Identifier: MIT
#include "Sim.hpp"
#include "../XeGraphics/core/Lifecycle.hpp"
#include "../XeFramebuffer/core/EdidAndPower.hpp"

static void sleepTest() {
    Sim mmio;
    mmio.regs={{0xc050,65537},{0xc340,16385}};
    DualGT domains;
    auto &gt=domains.gt;
    auto &lease=domains.lease;
    uint32_t css[130]={6,225,0,0,0x8086,0,227,96,96,1};
    css[16]=0x463500;
    Boot b{reinterpret_cast<uint8_t *>(css),sizeof(css),0x800000,0x900000};
    bool prepared=true;
    b.context=&prepared;
    b.quiesce=[](void *p){ *(bool *)p=false; };
    b.prepare=[](void *p,uint64_t root) {
        assert(!*(bool *)p && root==0x400000);
        return *(bool *)p=true;
    };
    Graphics gpu(mmio.io());
    AddressSpace space(0x400000);
    assert(!gpu.attachPower({}) && gpu.attachPower(lease) && gpu.start(b));
    auto activate=[&] {
        uint32_t ack[]={0x90001002,1,1};
        assert(!gpu.ready() && !gpu.activate());
        assert(gpu.guc.g2h.put(ack,3,2,false)==CTB::ok && gpu.guc.receive());
        assert(!gpu.ready() && gpu.activate() && gpu.ready() && !mmio.regs[0xdfc]);
        for (auto &g:gt) assert(g.mhz==(g.gt?0u:400u) && g.ceiling==1800 && !g.held);
    };
    activate();
    using P=DisplayPower;
    P display;
    struct Panel { uint64_t frame=1; bool dark=false, stale=false; } panel;
    P::Link link{&panel,[](void *ctx,P::Step step,PowerImage &image) {
        auto &p=*(Panel *)ctx;
        if (step==P::Save) image.generation=p.frame;
        if (step==P::Dark) p.dark=true;
        if (step==P::FreshLatch && !p.stale) image.generation=p.frame;
        if (step==P::Light) { assert(p.dark && !p.stale); p.dark=false; }
        return true;
    }};
    uint32_t id=0;
    uint64_t token=0;
    auto stage=[](void *p,uint64_t root,uint64_t stamp)->uint64_t {
        assert(root==0x400000 && stamp>*(uint64_t *)p);
        *(uint64_t *)p=stamp;
        return 1000000;
    };
    auto bind=[&] {
        assert(space.open(5) && space.open(6));
        assert(space.bind(0x1000000,0x2000000,65536,id));
    };
    bind();
    for (unsigned i=0;i<30;i++) {
        assert(space.submitPrepared(gpu,id,&token,stage) && gt[0].mhz==1400 && gt[0].held);
        auto old=token;
        auto handle=id;
        assert(display.setPowerState(i%2?P::Sleep:P::Blank,link) && panel.dark);
        assert(gpu.sleep() && gpu.sleep() && !gpu.ready() && !prepared);
        assert(!space.complete(gpu,old) && !space.submitPrepared(gpu,id,&token,stage));
        assert(space.close(gpu) && space.tables()==1);
        for (auto &g:gt) assert(g.reset && !g.held && g.mhz==(g.gt?0u:400u) && g.ticks==i+1);
        assert(space.renew() && gpu.resume(b,space.root()) && prepared);
        activate();
        bind();
        assert(id>handle && !space.submitPrepared(gpu,handle,&token,stage));
        assert(space.submitPrepared(gpu,id,&token,stage) && !space.complete(gpu,old));
        panel.stale=true;
        assert(!display.setPowerState(P::On,link) && panel.dark && !display.running());
        assert(space.complete(gpu,token) && gt[0].mhz==400 && !gt[0].held);
        panel.stale=false;
        ++panel.frame;
        assert(display.setPowerState(P::On,link) && display.running() && !panel.dark);
    }
    // A frozen MC6 counter must fail closed even if GT0 parks cleanly.
    gt[1].ticking=false;
    assert(space.close(gpu) && !gpu.sleep() && !gpu.active() && !gpu.suspended());
    assert(!gpu.resume(b,space.root()) && !gpu.ready() && !gt[0].held && !gt[1].held);
    puts("30 GPU + EdidAndPower cycles: RC6/MC6, boost, GuC, stale handles/stamps/frames rejected");
}
