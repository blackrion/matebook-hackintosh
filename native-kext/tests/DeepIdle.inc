// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/hw/Modeset.hpp"

namespace deep_idle {
struct PCI {
    uint16_t pm=8, cmd=6;
    bool stuck=false, decode=true;
    bool findPCICapability(unsigned id,uint8_t *offset) {
        assert(id==1); *offset=0x40; return true;
    }
    uint16_t configRead16(unsigned r) {
        assert(r==4 || r==0x44);
        return r==4 ? cmd:pm;
    }
    void configWrite16(unsigned r,uint16_t v) {
        assert(r==0x44 && !(v&0x8000) && !((pm^v)&0x7ffc));
        if (!stuck) pm=(pm&0x8000)|v;
        if ((pm&3)==3) cmd=0;
    }
    void setMemoryEnable(bool on) { assert(on && !(pm&3)); if (decode) cmd|=2; }
    void setBusLeadEnable(bool on) { assert(on && (cmd&2)); cmd|=4; }
};

struct Output {
    Sim &hw;
    DptPool &pool;
    Modeset modes;
    SharedTile tiles[2]{};
    VBlank source;
    uint64_t time=0,done=0;
    unsigned cancellations=0;
    Transaction pipe;
    static inline thread_local Sim *current;
    static void tick() {
        auto &r=current->regs;
        ++r[Modeset::frame];
        r[0x701ac]=r[Modeset::surf];
    }
    Output(Sim &s,DptPool &d):hw(s),pool(d),pipe(s.io(),this,[](void *ctx,uint64_t f){
        auto &o=*static_cast<Output *>(ctx);
        if (!f) ++o.cancellations;
        o.done=f;
    }) {
        auto &r=hw.regs;
        r[Modeset::blank]=r[Modeset::vt]; r[Modeset::sync]=Modeset::pulse;
        assert(GOP::probe(DisplayRead::from(hw.io()),modes.boot));
        assert(blank()==Panel::Result::Idle);
    }
    Panel::Result blank() {
        current=&hw; tick();
        hw.regs[0x44200]=0x80010000; hw.regs[0x44408]=1;
        time+=PanelMode::frameNs;
        return source.handle(hw.io(),pipe,1<<16,time);
    }
    void submit(unsigned n,bool arm) {
        auto &tile=tiles[n%2];
        tile.pa=0x300000000ull+(n%2)*0x2000000;
        auto p=tile.pages();
        XeSurfaceLayout l{XeRGB10A2,1,1,2880,1920,pixelBytes,{{2880,1920,4,11520,0}}};
        assert(pipe.importSurface(pool,{n,2*n-1},l,{p.descriptor,p.pin,p.page,p.drop},2*n,500));
        if (arm) assert(pipe.produced(2*n,time+100));
        assert(!pipe.idle() && tile.refs==1);
    }
    bool restore(unsigned old,unsigned armed) {
        current=&hw;
        return modes.handBack(hw.io(),old,armed,tick);
    }
    void power(unsigned state) {
        using P=DisplayPower;
        auto ok=pipe.power.setPowerState(state,{this,[](void *ctx,P::Step step,PowerImage &image) {
            auto &o=*static_cast<Output *>(ctx);
            if (step==P::Save) {
                image.generation=o.time;
                image.color.encode(nullptr,nullptr,nullptr,0);
            }
            if (step==P::ExitPSR) return o.pipe.activity();
            if (step==P::StopFlips) return o.pipe.drain([&](unsigned a,unsigned b){return o.restore(a,b);});
            if (step==P::Restore) return o.pipe.power.restore(o.hw.io());
            if (step==P::FreshLatch) ++image.generation;
            return true;
        }});
        assert(ok);
        if (state==P::On) {
            hw.regs[Modeset::frame]=0;
            source.rebase();
            pipe.awaitingFrame=true;
        }
    }
};

static void run(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    SleepPCI pm;
    PCIState state;
    PCI pci;
    unsigned delay=0;
    auto wait=[&](unsigned ms){ delay+=ms; };
    pci.pm=0x8108;
    pci.stuck=true;
    assert(pm.park(&pci,state,wait) && pm.error==SleepPCI::Timeout && delay==10 && !pm.sleeps);
    pci.stuck=false;
    assert(pm.park(&pci,state,wait) && pci.pm==0x810b);
    pci.stuck=true;
    assert(!pm.wake(&pci,state,wait) && !pm.wakes);
    pci.stuck=false; pci.decode=false;
    assert(!pm.wake(&pci,state,wait) && !pm.wakes);
    pci.decode=true;
    assert(pm.wake(&pci,state,wait) && pci.pm==0x8108 && pci.cmd==6);
    pm={}; pci={};
    auto &bank=*gpu.clients;
    assert(bank.open(7,Contexts::Display,owner.clientSpace(0)->root())==0);
    assert(bank.open(8,Contexts::Compute,owner.clientSpace(1)->root())==1);
    auto pool=b.boot.leaseSurfaces();
    assert(pool);
    // Two independent display owners exercise simultaneous armed and
    // unsignalled flips without violating Pipe A's single-pending rule.
    Sim other;
    other.regs=b.regs;
    DptPool second;
    std::vector<uint64_t> tables(3*8192);
    assert(second.attach(tables.data(),3*65536,0x8000000));
    Output a(b,*pool),z(other,second);
    for (unsigned i=1;i<=50;++i) {
        unsigned n=2*i-1;
        a.submit(n,true); z.submit(n,false);
        assert(bank.submit(1,8,i) && bank.busy());
        if (i==1) {
            delay=0;
            assert(!gpu.drain([]{},wait) && delay==50 && !gpu.sleep());
            assert(!a.pipe.drain([](unsigned,unsigned){return false;}) && pool->count()==1 && !a.cancellations);
        }
        assert(gpu.drain([&]{assert(bank.retire(1,8,i));},wait));
        for (auto out:{&a,&z}) {
            out->power(DisplayPower::Sleep);
            assert(out->pipe.idle() && !out->pipe.produced(2*n,out->time+200) && out->cancellations==i);
        }
        assert(second.handBack(z.modes.boot.surface,other.regs[0x701ac]));
        assert(gpu.sleep() && !b.regs[0xdfc] && !b.regs[0xd84] && !b.regs[0x380dfc]);
        for (auto out:{&a,&z}) assert(!out->pool.count() && !out->tiles[0].refs && !out->tiles[1].refs);
        assert(pci.pm==8 && pm.park(&pci,state,wait) && pci.pm==11 && pm.sleeps==i);
        delay=0;
        assert(pm.wake(&pci,state,wait) && pci.pm==8 && pci.cmd==6 && delay==10 && pm.wakes==i);
        b.registrations.clear();
        assert(owner.space->renew() && gpu.resume(owner.boot,owner.space->root()) && gpu.guc.receive() && gpu.activate());
        assert((b.registrations==std::vector<unsigned>{4,5}) && bank.restored==2*i);
        for (auto out:{&a,&z}) {
            out->power(DisplayPower::Blank);
            out->power(DisplayPower::On);
            out->submit(n+1,true);
            assert(out->blank()==Panel::Result::Latched && out->done==2*(n+1) && out->pipe.idle());
            assert(out->pipe.firstFrames==i && !out->pipe.stats().missed && !out->pipe.stats().skipped);
        }
    }
    // Exercise the IRQ cancellation result used by XeFramebuffer when the
    // first post-wake producer never signals. The live plane stays pinned.
    z.pipe.awaitingFrame=true;
    z.submit(101,false);
    assert(z.blank()==Panel::Result::Pending && second.count()==2);
    assert(z.blank()==Panel::Result::Restored && z.pipe.idle() && second.count()==1);
    assert(!z.pipe.produced(202,z.time+100) && z.pipe.firstFrames==50);
    assert(a.restore(a.pipe.scanout(),0) && b.boot.handBack() && !pool->count());
    assert(z.restore(z.pipe.scanout(),0) && second.handBack(z.modes.boot.surface,other.regs[0x701ac]) && second.detach());
    puts("Deep Idle 50/50 PMCSR 0008->000B->0008, 100 cancellations, 0 pending/pins, 100 GuC rebinds, 100/100 first VBlank");
}
}
