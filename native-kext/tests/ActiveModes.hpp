// SPDX-License-Identifier: MIT
#pragma once
#include "Sim.hpp"
#include "AuxSim.hpp"
#include "../XeFramebuffer/hw/Modeset.hpp"
#include "../XeFramebuffer/core/Stream.hpp"
#include "../XeFramebuffer/core/Transaction.hpp"
#include "../XeGraphics/core/Discovery.hpp"

namespace active_test {
using namespace xe;
using M=Modeset;
struct PanelSim : Sim {
    static inline thread_local PanelSim *current;
    unsigned pauses=0, drop=0;
    bool frozen=false, stallAfterArm=false;
    std::unordered_map<unsigned,unsigned> pending;
    PanelSim() {
        current=this;
        regs[0x70008]=0xc0000000;
        regs[0x60400]=0x8a100006;
        regs[0x70030]=0x20;
        regs[0x60000]=(3249u<<16)|2879;
        regs[0x70190]=(1919u<<16)|2879;
        regs[M::vt]=regs[M::blank]=(2047u<<16)|1919;
        regs[M::sync]=M::pulse;
        regs[M::ctl]=0x84000000;
        regs[M::stride]=0x3a7400b4;
        regs[M::surf]=regs[0x701ac]=0x400000;
    }
    static void tick() {
        auto &s=*current;
        ++s.pauses;
        if (s.frozen) return;
        ++s.regs[M::frame];
        if (!s.pending.count(M::surf)) return;
        for (auto pair:s.pending) s.regs[pair.first]=pair.second;
        s.regs[0x701ac]=s.regs[M::surf];
        s.pending.clear();
    }
    static void stage(void *ctx,unsigned reg,unsigned value) {
        auto &s=*static_cast<PanelSim *>(ctx);
        constexpr unsigned order[]={M::blank,M::sync,M::vt,M::stride,M::ctl,M::surf};
        if (reg==M::color) {
            assert(s.writes.size()%6==3);
            s.pending[reg]=value;
            return;
        }
        assert(reg==order[s.writes.size()%6]);
        s.writes.push_back(reg);
        if (reg==s.drop) { s.drop=0; return; }
        s.pending[reg]=value;
        if (reg==M::surf && s.stallAfterArm) s.frozen=true;
    }
};
static void run() {
    PanelSim hw;
    XeMMIO io{&hw,Sim::read,PanelSim::stage,[](unsigned){}};
    M m;
    assert(GOP::probe(DisplayRead::from(io),m.boot));
    Scanout boot=m.startup(), fast{1,1}, slow{2,1}, low{2,0};
    auto change=[&](Scanout from,Scanout to) { return m.change(io,from,to,PanelSim::tick); };
    assert(!boot.depth && change(boot,boot)==M::Unchanged && hw.writes.empty());
    hw.regs[0x60420]=1u<<31;
    assert(change(boot,fast)==M::Unsafe && hw.writes.empty());
    hw.regs[0x60420]=0;
    assert(change(boot,fast)==M::Applied && hw.regs[M::ctl]==0x82100000 && hw.regs[M::stride]==180);
    assert(change(fast,slow)==M::Applied && hw.regs[M::vt]==((4095u<<16)|1919));
    assert(change(slow,low)==M::Applied && change(low,slow)==M::Applied);
    assert(change(slow,fast)==M::Applied && hw.writes.size()==30);
    hw.frozen=true;
    assert(change(fast,slow)==M::Timeout && hw.writes.size()==30 && m.matches(io,fast));
    hw.frozen=false;
    hw.drop=M::vt;
    assert(change(fast,slow)==M::Readback && m.matches(io,boot) && hw.writes.size()==42);
    hw.drop=M::ctl;
    assert(change(boot,fast)==M::Readback && m.matches(io,boot));
    constexpr unsigned tile=0x4000000;
    auto flip=[&] {
        hw.regs[M::surf]=hw.regs[0x701ac]=tile;
        hw.regs[M::ctl]=0x82100000|M::tile4;
        hw.regs[M::stride]=0x3a74005a;
        hw.regs[M::color]=1u<<13;
    };
    flip();
    auto tiled=[&](Scanout from,Scanout to) { return m.change(io,from,to,PanelSim::tick,tile); };
    assert(change(fast,slow)==M::Unsafe);
    hw.regs[M::stride]=180;
    assert(tiled(fast,slow)==M::Unsafe);
    flip();
    assert(tiled(fast,slow)==M::Applied && m.matches(io,slow,tile));
    // Flip a second producer-owned surface while the 60 Hz mode is live.
    Sim producer;
    producer.regs=hw.regs;
    producer.regs[0x60410]=0x41;
    uint64_t completed=0;
    Transaction tx(producer.io(),&completed,[](void *ctx,uint64_t id) {
        *static_cast<uint64_t *>(ctx)=id;
    });
    tx.setRefresh(60);
    auto period=2*PanelMode::frameNs;
    assert(tx.vblank(1,period)==Panel::Result::Idle);
    assert(tx.submitTransaction(10,tile*2,0) && tx.produced(10,period+1));
    assert(!tx.scanout() && !completed && producer.writes.back()==M::surf);
    producer.regs[0x701ac]=tile*2;
    ++producer.regs[M::frame];
    assert(tx.vblank(2,period*2)==Panel::Result::Latched);
    assert(tx.scanout()==tile*2 && completed==10 && !tx.stats().phaseErrorNs);
    assert(m.matches(producer.io(),slow,tx.scanout()));
    assert(tiled(slow,fast)==M::Applied && m.matches(io,fast,tile));
    hw.drop=M::vt;
    assert(tiled(fast,slow)==M::Readback && m.matches(io,boot));
    flip();
    hw.drop=M::surf;
    assert(tiled(fast,low)==M::Readback && m.matches(io,boot));
    flip();
    assert(tiled(fast,low)==M::Applied && m.matches(io,low));
    assert(change(low,boot)==M::Applied);
    Stream stream;
    auto read=[](unsigned block,uint8_t *dst) {
        if (block>1) return false;
        memset(dst,block+7,128);
        return true;
    };
    uint8_t message[141]={1};
    message[8]=1;
    message[140]=42;
    unsigned long bytes=139;
    assert(stream.query(0x988,message,12,message,&bytes,read)==Control::Invalid);
    bytes=141;
    assert(stream.query(0x988,message,12,message,&bytes,read)==Control::Success);
    assert(bytes==140 && message[12]==8 && message[139]==8 && message[140]==42);
    message[8]=8;
    assert(stream.query(0x988,message,12,message,&bytes,read)==Control::Invalid);
    message[10]=1;
    assert(stream.query(0x989,message,36,nullptr,nullptr,read)==Control::Success);
    message[10]=0;
    assert(stream.query(0x989,message,36,message,&bytes,read)==Control::Success);
    assert(bytes==36 && message[10]==1);
    message[19]=0;
    assert(stream.query(0x989,message,36,nullptr,nullptr,read)==Control::Success);
    assert(stream.query(0x989,message,36,message,&bytes,read)==Control::Offline);
    struct Registry {
        bool id=false, name=false, reject=false;
        bool setProperty(const char *key,unsigned value,unsigned bits) {
            return id=!strcmp(key,"IOVARendererID") && value==0x01080001 && bits==32;
        }
        bool setProperty(const char *key,const char *value) {
            return name=!reject && !strcmp(key,"IODVDBundleName") && !strcmp(value,"XeVADriver");
        }
        void removeProperty(const char *key) { assert(!strcmp(key,"IOVARendererID")); id=false; }
    } service;
    assert(publishVA(service,false) && !service.id && !service.name);
    service.reject=true;
    assert(!publishVA(service,true) && !service.id && !service.name);
    service.reject=false;
    assert(publishVA(service,true) && service.id && service.name);
    AuxSim sink;
    A aux({&sink,AuxSim::load,AuxSim::store,[](unsigned){}});
    unsigned level=0;
    sink.dp[0x701]=1; sink.dp[0x702]=6; sink.dp[0x724]=12;
    assert(aux.slider(level,false)==A::Ok && level==1024 && !sink.dp[0x721] && !sink.steps);
    sink.dp[0x721]=2;
    sink.dp[0x722]=8;
    assert(aux.slider(level,false)==A::Ok && level==512);
    for (unsigned target:{0u,1024u,512u}) {
        sink.steps=0;
        level=target;
        assert(aux.slider(level,true)==A::Ok && sink.steps==5);
        for (unsigned i=1;i<5;++i)
            assert(target==1024 ? sink.ramp[i]>sink.ramp[i-1] : sink.ramp[i]<sink.ramp[i-1]);
        assert(sink.ramp[4]==(target==0 ? 1u : target==1024 ? 4095u : 2048u));
    }
    sink.reply=0x10;
    level=731;
    assert(aux.slider(level,true)==A::Nack);
    sink.reply=0;
    sink.nackAt=sink.calls+8;
    assert(aux.slider(level,true)==A::Nack && sink.dp[0x722]==8 && !sink.dp[0x723]);
    assert(aux.slider(level,true)==A::Ok);
    auto hi=sink.dp[0x722],lo=sink.dp[0x723];
    Control agdc;
    agdc.setOnline(true);
    auto port=[&](bool connected) {
        agdc.setConnected(connected);
        unsigned long bytes=12;
        uint32_t data[]={1,0,42};
        assert(agdc.query(0x925,4,data,&bytes,data)==Control::Success && data[2]==connected);
    };
    alignas(8) uint8_t config[0xb1]={};
    config[0xb0]=0x5a;
    unsigned long length=0xaf;
    assert(agdc.query(0x921,4,config,&length,config)==Control::Invalid);
    length=sizeof(config);
    assert(agdc.query(0x921,4,config,&length,config)==Control::Offline);
    for (unsigned id:{1u,2u}) {
        agdc.setTiming(id);
        assert(agdc.query(0x921,4,config,&length,config)==Control::Success);
        IODetailedTimingInformationV2 t{};
        memcpy(reinterpret_cast<uint8_t *>(&t)+12,config+16,0x94);
        assert(t.pixelClock==798720000 && t.verticalBlanking+1920==id*2048);
        assert(t.bitsPerColorComponent==kIOBitsPerColorComponent10);
        assert(length==0xb0 && config[0xa4]==1 && config[0xac]==1 && config[0xb0]==0x5a);
    }
    Control cold;
    cold.setLink(8);
    cold.setTiming(1);
    cold.setOnline(true);
    assert(cold.query(0x921,4,config,&length,config)==Control::Success);
    IODetailedTimingInformationV2 coldTiming{};
    memcpy(reinterpret_cast<uint8_t *>(&coldTiming)+12,config+16,0x94);
    assert(coldTiming.bitsPerColorComponent==kIOBitsPerColorComponent8);
    assert(change(boot,fast)==M::Applied);
    using Power=DisplayPower;
    struct Sleep {
        M &m;
        XeMMIO &io;
        A &aux;
        AuxSim &sink;
        unsigned level;
        bool lit=true;
    } sleep{m,io,aux,sink,level};
    Power power;
    Power::Link link{&sleep,[](void *ctx,Power::Step step,PowerImage &image) {
        auto &s=*static_cast<Sleep *>(ctx);
        Scanout fastMode{1,1};
        switch (step) {
        case Power::Save:
            image.generation=1;
            return s.m.matches(s.io,fastMode);
        case Power::Dark:
            s.lit=false;
            s.sink.dp[0x722]=s.sink.dp[0x723]=0;
            return true;
        case Power::Down:
            return s.m.change(s.io,fastMode,s.m.startup(),PanelSim::tick)==M::Applied;
        case Power::FreshLatch:
            if (!s.m.matches(s.io,fastMode) &&
                s.m.change(s.io,s.m.startup(),fastMode,PanelSim::tick)!=M::Applied) return false;
            if (s.aux.slider(s.level,true)!=A::Ok) return false;
            ++image.generation;
            return true;
        case Power::Light:
            s.lit=true;
            return true;
        default: return true;
        }
    }};
    assert(power.setPowerState(Power::Sleep,link) && !sleep.lit && m.matches(io,boot));
    port(false);
    assert(agdc.query(0x921,4,config,&length,config)==Control::Offline);
    sink.timeout=true;
    assert(!power.setPowerState(Power::On,link) && !sleep.lit && !power.running());
    sink.timeout=false;
    assert(power.setPowerState(Power::On,link) && sleep.lit && m.matches(io,fast));
    assert(sink.dp[0x722]==hi && sink.dp[0x723]==lo);
    port(true);
    hw.stallAfterArm=true;
    assert(change(fast,slow)==M::Lost);
    puts("Active EDO142: GOP8, 120/60 x 8/10, timeout, rollback, wake AUX, HPD and lost latch passed");
}
}
