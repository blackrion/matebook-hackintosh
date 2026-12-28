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
    AuxSim sink;
    A aux{{&sink,AuxSim::load,AuxSim::store,[](unsigned){}}};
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
    auto bad=recovery.open(), good=recovery.open(), copy=recovery.open();
    auto guilty=recovery.submit(R::CCS0,bad), replay=recovery.submit(R::CCS0,good);
    auto stale=recovery.head(R::CCS0);
    Scheduler scheduler(admission);
    XeKernelCommand cmd{2,sizeof(cmd),0};
    Scheduler::Job job{};
    assert(scheduler.submitJob(Scheduler::Background,{guilty,2},&cmd,sizeof(cmd)));
    board.hangCompute=true;
    assert(board.boot.stage(as.root(),guilty,R::CCS0));
    assert(scheduler.next(job) && job.remaining==1 && gpu.compute.schedule(job.token,30*PanelMode::frameNs));
    for (unsigned i=1;i<=121;i++) {
        unsigned slot=(i-1)%3;
        auto producer=writers[slot],ws=readers[slot];
        uint64_t now=i*PanelMode::frameNs;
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
        if (i==121) {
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
        auto fence=recovery.submit(R::RCS0,good);
        assert(scheduler.submitJob(Scheduler::High,{fence,1},&cmd,sizeof(cmd)));
        assert(scheduler.next(job) && job.token==fence && !job.remaining);
        if (i==1) assert(scheduler.next(job) && job.token==guilty && !job.remaining);
        auto write=surfaces.submit(producer,true);
        assert(write && !surfaces.submit(ws,false));
        auto stamp=display.frame(i);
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
        if (i==121) assert(power.setPowerState(P::On,link) && power.running() && !screen.dark);
    }
    assert(!internal.pending() && !external.resources() && external.status()==ExternalPipe::Detached);
    assert(!scheduler.next(job) && admission.snapshot().value[Admission::preemptions]==1);
    for (unsigned i=0;i<3;i++)
        assert(surfaces.close(writers[i],6) && surfaces.close(readers[i],8) && !surfaces.refs(board.boot.scanout(i)));
    assert(display.sequence[0]==121 && display.sequence[1]==1 && display.sequence[2]==121);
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
        unsigned expect=i==Counters::hang || i==Counters::reset || i==Counters::banned_clients ? 1 :
                        i==Counters::rc6_transitions || i==Counters::mc6_transitions ? 2 : 0;
        assert(xe.value[i]==expect);
        assert(fb.value[i]==(i==FbCounters::intervals ? 120u : i==FbCounters::bpc10_active ? 121u : 0u));
    }
    active_test::run();
    auto after=fbCounters.snapshot();
    for (unsigned i=0;i<9;i++)
        assert(after.value[i]==fb.value[i]+unsigned(i==FbCounters::bpc10_active));
    puts("Joint 7D55: 120 triple-buffer frames + 1 wake, 16 resources, HPD, CCS timeout/replay, RCS IRQ + BCS CT stamp, AUX wake, 18 counters clean");
}
