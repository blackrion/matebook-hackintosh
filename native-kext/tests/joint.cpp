// SPDX-License-Identifier: MIT
#include "Continuous.hpp"
#include "Modes.hpp"
#include "ActiveModes.hpp"
#include "AuxSim.hpp"
#include "../XeGraphics/core/Recovery.hpp"
#include "../XeGraphics/core/SurfaceSessions.hpp"
#include "../XeFramebuffer/core/DualDisplay.hpp"
#include <mutex>
#include <thread>

using P=DisplayPower;
using R=Recovery;
struct Screen {
    struct Sink : AuxSim {
        bool interruptRamp=false, sleepRequested=false;
        static void store(void *ctx,uint32_t reg,uint32_t value) {
            auto &s=*static_cast<Sink *>(ctx);
            AuxSim::store(&s,reg,value);
            if (s.interruptRamp && s.steps==2) {
                s.sleepRequested=true;
                s.interruptRamp=false;
                s.nackAt=s.calls+1; // sink drops the next readback
            }
        }
    } sink;
    A aux{{&sink,AuxSim::load,Sink::store,[](unsigned){}}};
    uint64_t latched=0;
    bool dark=false;
    static bool step(void *ctx,P::Step step,PowerImage &image) {
        auto &s=*static_cast<Screen *>(ctx);
        auto &d=s.sink;
        switch (step) {
        case P::Save: image.generation=s.latched; break;
        case P::Dark: {
            uint8_t zero[2]={};
            s.dark=true;
            return s.aux.write(0x722,zero,2)==A::Ok && !d.dp[0x722] && !d.dp[0x723];
        }
        case P::Train:
            d.cr=d.eq=0;
            return s.dark && s.aux.retrain(4,AuxSim::phy,&d)==A::Ok && s.aux.check(4)==A::Ok;
        case P::FreshLatch: image.generation=s.latched; break;
        case P::Light:
            assert(s.dark && s.aux.resume()==A::Ok && d.dp[0x722]==8 && !d.dp[0x723]);
            s.dark=false;
            break;
        default: break;
        }
        return true;
    }
};

static void scenario(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    auto &as=*owner.space;
    Screen screen;
    auto d=screen.sink.dp;
    d[2]=4; d[3]=128; d[0x701]=1; d[0x702]=6; d[0x724]=12;
    assert(screen.aux.brightness(50,0)==A::Ok);
    P power;
    P::Link link{&screen,Screen::step};
    InternalPipe internal(fbCounters);
    ExternalPipe external;
    uint8_t edid[128]={0,255,255,255,255,255,255,0};
    edid[18]=1; edid[19]=4; edid[20]=128;
    uint8_t timing[]={0x02,0x3a,0x80,0x18,0x71,0x38,0x2d,0x40,88,44,0x45,0};
    memcpy(edid+54,timing,sizeof(timing));
    for (unsigned i=0;i<127;i++) edid[127]-=edid[i];
    SurfaceSessions<std::mutex> surfaces;
    Continuous display(board,gpu,as);
    uint64_t writers[3],readers[3];
    for (unsigned i=0;i<3;i++) {
        auto id=board.boot.scanout(i);
        writers[i]=surfaces.importSurface(id);
        readers[i]=surfaces.importSurface(id);
        assert(id && writers[i] && readers[i] && surfaces.refs(id)==2);
    }
    R recovery;
    auto bad=recovery.open(), good=recovery.open(R::Compositor), copy=recovery.open();
    auto guilty=recovery.submit(R::CCS0,bad), replay=recovery.submit(R::CCS0,good);
    auto stale=recovery.head(R::CCS0);
    Scheduler scheduler(admission);
    XeKernelCommand cmd{2,sizeof(cmd),0};
    Scheduler::Job job{};
    assert(scheduler.submitJob(Scheduler::Background,{guilty,2},&cmd,sizeof(cmd)));
    board.hangCompute=true;
    assert(board.boot.stage(as.root(),guilty,R::CCS0));
    assert(scheduler.next(job) && job.remaining==1 && gpu.compute.schedule(job.token,30*PanelMode::frameNs));
    using M=Modeset;
    M modeset;
    auto io=board.mmio();
    assert(GOP::probe(DisplayRead::from(io),modeset.boot));
    board.regs[M::blank]=board.regs[M::vt];
    board.regs[M::sync]=M::pulse;
    static thread_local Continuous *panel;
    panel=&display;
    auto tick=[] { panel->blank(); };
    Scanout mode{1,1};
    uint64_t now=0;
    for (unsigned i=1;i<=6001;i++) {
        if (i>1 && (i-1)%120==0) {
            // Hand back the live Tile4 plane before changing pixel depth.
            auto pinned=display.pipe.scanout();
            Scanout linear{3-mode.id,0};
            assert(display.pipe.idle() && pinned && modeset.matches(io,mode,pinned));
            assert(modeset.change(io,mode,linear,tick,pinned)==M::Applied);
            assert(modeset.matches(io,linear) && io.read(0x701ac)==modeset.boot.surface);
            display.pipe.releaseScanout();
            mode={linear.id,1};
            assert(modeset.change(io,linear,mode,tick)==M::Applied && modeset.matches(io,mode));
            display.pipe.setRefresh(mode.hz());
            display.period=PanelMode::frameNs*mode.id;
            assert(internal.setRefresh(mode.hz()));
            // Four idle IRQs per transition, no frame counter reset.
            assert(display.vbl.count()==i+4*((i-1)/120));
        }
        unsigned slot=(i-1)%3;
        auto producer=writers[slot],ws=readers[slot];
        now+=display.period;
        if (i==5) external.hpd(ExternalPipe::DP,true,now);
        if (i==12) assert(external.settle(now,edid,sizeof(edid),true));
        if (i==30) {
            assert(!recovery.timeout(R::CCS0,gpu.compute,now-1));
            assert(recovery.timeout(R::CCS0,gpu.compute,now) && !recovery.submit(R::RCS0,bad));
            assert(!recovery.retire(R::CCS0,stale));
        }
        if (i==31) assert(recovery.acknowledge(R::CCS0,R::Quiescing,true));
        if (i==32) assert(recovery.acknowledge(R::CCS0,R::Resetting,true));
        if (i==33) {
            auto &ccs=gpu.compute;
            assert(ccs.registerLRC(2,owner.boot.computeGGTT,4) && ccs.enable(now+1000) && ccs.receive());
            assert(recovery.acknowledge(R::CCS0,R::Rebinding,ccs.state()==GuCTransport::ready));
            auto ticket=recovery.head(R::CCS0);
            assert(ticket.fence==replay && ticket.epoch!=stale.epoch);
            board.hangCompute=false;
            assert(!display.words[64] && board.boot.stage(as.root(),replay,R::CCS0));
            assert(ccs.schedule(replay,now+2000) && !ccs.retire(guilty) && ccs.retire(display.words[64]));
            assert(recovery.retire(R::CCS0,ticket));
            display.signal(1);
        }
        if (i==65) {
            auto epoch=external.epoch();
            assert(external.queueFlip(i));
            external.hpd(ExternalPipe::DP,false,now);
            assert(!external.complete(epoch,i) && !external.resources());
        }
        if (i==72) assert(external.settle(now,nullptr,0,false));
        if (i==6001) {
            // Sleep requested between the second ramp step and its readback.
            // The serialized AUX operation rolls back before DPMS takes over.
            unsigned target=900;
            screen.sink.steps=0;
            screen.sink.interruptRamp=true;
            assert(screen.aux.slider(target,true)==A::Nack);
            assert(screen.sink.sleepRequested && screen.sink.steps==3 && screen.sink.ramp[1]>screen.sink.ramp[0] &&
                   screen.sink.ramp[2]==2048 && d[0x722]==8 && !d[0x723]);
            assert(as.close(gpu) && as.tables()==1);
            assert(power.setPowerState(P::Blank,link) && screen.dark && !internal.pending());
            assert(power.setPowerState(P::Sleep,link) && gpu.sleep() && !board.boot.scanout());
            assert(!gpu.ready() && as.renew() && gpu.resume(owner.boot,as.root()));
            assert(gpu.guc.receive() && gpu.activate() && gpu.compute.state()==GuCTransport::ready);
            assert(!as.complete(gpu,i-1) && !power.setPowerState(P::On,link) && screen.dark);
            display.bind();
            display.vbl.rebase();
        }
        auto transfer=recovery.submit(R::BCS0,copy);
        assert(transfer && recovery.head(R::BCS0).fence==transfer);
        assert(board.boot.stage(as.root(),transfer,R::BCS0) && gpu.copy.schedule(transfer,now+1000));
        // Inject real CT expiry in the software model. Keep the normal
        // display ticket on the same recovery queue as the attacker.
        auto expire=[&](R::Engine lane,uint64_t owner) {
            GuCTransport ct;
            uint32_t ack[]={0x90001002,7,1};
            assert(ct.registerLRC(7,0x1000,4) && ct.enable(20));
            assert(ct.g2h.put(ack,3,0,false)==CTB::ok && ct.receive());
            auto old=recovery.head(lane);
            assert(ct.schedule(old.fence,40) && recovery.timeout(lane,ct,40));
            assert(!recovery.submit(lane,owner) && !recovery.close(owner));
            assert(recovery.acknowledge(lane,R::Quiescing,true));
            assert(recovery.acknowledge(lane,R::Resetting,true));
            assert(!recovery.acknowledge(lane,R::Rebinding,false));
            assert(!recovery.submit(lane,owner));
            assert(ct.registerLRC(8,0x2000,4) && ct.enable(60));
            ack[1]=8;
            assert(ct.g2h.put(ack,3,0,false)==CTB::ok && ct.receive());
            assert(recovery.acknowledge(lane,R::Rebinding,ct.state()==GuCTransport::ready));
            assert(!recovery.retire(lane,old));
        };
        if (i==80) for (unsigned j=0;j<3;j++) {
            assert(recovery.submit(R::RCS0,good));
            expire(R::RCS0,good);
        }
        bool attack=i>=40 && i<72;
        auto lane=i%2 ? R::RCS0 : R::CCS0;
        uint64_t attacker=0;
        if (attack) {
            attacker=recovery.open();
            for (unsigned n=0;n<31;n++) assert(recovery.submit(lane,attacker));
            assert(!recovery.submit(lane,attacker));
        }
        auto fence=recovery.submit(R::RCS0,good);
        if (attack) {
            expire(lane,attacker);
            assert(!recovery.submit(R::BCS0,attacker) && recovery.close(attacker));
            assert(recovery.head(R::RCS0).fence==fence);
        }
        assert(scheduler.submitJob(Scheduler::High,{fence,1},&cmd,sizeof(cmd)));
        assert(scheduler.next(job) && job.token==fence && !job.remaining);
        if (i==1) assert(scheduler.next(job) && job.token==guilty && !job.remaining);
        auto write=surfaces.submit(producer,true);
        assert(write && !surfaces.submit(ws,false));
        if (i>=30 && i<=33)
            assert(!screen.dark && screen.latched==i-1 && io.read(0x701ac)==display.pipe.scanout() &&
                   modeset.matches(io,mode,display.pipe.scanout()) && d[0x722]==8);
        auto stamp=display.frame(i);
        assert(modeset.matches(io,mode,board.boot.scanout(slot)));
        assert(display.words[80]==transfer && gpu.copy.retire(display.words[80]));
        assert(recovery.retire(R::BCS0,recovery.head(R::BCS0)));
        display.signal(2);
        assert(recovery.head(R::RCS0).fence==fence && recovery.retire(R::RCS0,recovery.head(R::RCS0)));
        assert(surfaces.retire(producer,write));
        auto read=surfaces.submit(ws,false);
        assert(read && internal.queueFlip(stamp,i) && internal.produced(stamp));
        std::thread reader([&] {
            auto shared=surfaces.submit(producer,false);
            assert(shared && surfaces.retire(producer,shared));
        });
        assert(!surfaces.submit(ws,true));
        if (external.status()==ExternalPipe::Active)
            assert(external.queueFlip(stamp) && external.complete(external.epoch(),stamp));
        screen.latched=internal.vblank(i,now);
        reader.join();
        assert(screen.latched==i && surfaces.retire(ws,read));
        if (i==6001) assert(power.setPowerState(P::On,link) && power.running() && !screen.dark);
    }
    assert(!internal.pending() && !external.resources() && external.status()==ExternalPipe::Detached);
    assert(!scheduler.next(job) && admission.snapshot().value[Admission::preemptions]==1);
    for (unsigned i=0;i<3;i++)
        assert(surfaces.close(writers[i],6) && surfaces.close(readers[i],8) && !surfaces.refs(board.boot.scanout(i)));
    assert(display.sequence[0]==6001 && display.sequence[1]==1 && display.sequence[2]==6001);
    assert(recovery.stats.faults==3 && recovery.stats.recovered==3 && recovery.stats.rebuilt==1);
    assert(as.close(gpu) && recovery.close(copy));
    assert(recovery.close(bad) && recovery.close(good) && as.tables()==1);
}

int main(int argc,char **argv) {
    modes();
    Board board;
    board.run(argc==2 ? argv[1] : nullptr,scenario);
    auto xe=graphicsCounters.snapshot();
    auto fb=fbCounters.snapshot();
    for (unsigned i=0;i<9;i++) {
        unsigned expect=i==Counters::hang || i==Counters::reset ? 36 : i==Counters::banned_clients ? 33 :
                        i==Counters::rc6_transitions || i==Counters::mc6_transitions ? 2 : 0;
        assert(xe.value[i]==expect);
        assert(fb.value[i]==(i==FbCounters::intervals ? 6000u : i==FbCounters::bpc10_active ? 6001u : 0u));
    }
    active_test::run();
    auto after=fbCounters.snapshot();
    for (unsigned i=0;i<9;i++)
        assert(after.value[i]==fb.value[i]+unsigned(i==FbCounters::bpc10_active));
    puts("Joint 7D55: 32 flood/TDR, 3 compositor recoveries, 1 rebuild, 50 x 120 triple-buffer frames, Tile4/linear 120/60 Hz + 1 wake, 16 resources, HPD, CCS timeout/replay, RCS IRQ + BCS CT stamp, AUX wake, 18 counters clean");
}
