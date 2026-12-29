// SPDX-License-Identifier: MIT
#include "Continuous.hpp"
#include <thread>
#include <mutex>
#include "../XeGraphics/core/FamilyList.hpp"
static void replayMetal(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    FILE *f=fopen(getenv("XE_METAL_REPLAY"),"rb");
    auto &as=*owner.clientSpace(1);
    assert(f && as.open(5) && as.open(6));
    uint32_t ids[12]={};
    for (unsigned i=1;i<12;i++) {
        assert(as.bind(0x123410000000ull+i*0x100000,0x20000000+i*0x100000,262144,ids[i]));
    }
    unsigned engines=0;
    for (unsigned i=1;i<=7;i++) {
        XeBatchExec cmd{};
        uint32_t words[1024]={};
        assert(fread(&cmd,sizeof(cmd),1,f)==1 && cmd.batchResourceID>0 && cmd.batchResourceID<12 &&
               !cmd.batchOffset && cmd.batchBytes<=sizeof(words) && fread(words,cmd.batchBytes,1,f)==1);
        auto inspect=[](void *ptr,unsigned offset,unsigned bytes,uint32_t &end) {
            if (offset || bytes>4096 || bytes<4 || bytes%4) return false;
            end=static_cast<uint32_t *>(ptr)[bytes/4-1];
            return true;
        };
        as.familyStamp=i;
        assert(as.dispatchExec(gpu,cmd,ids[cmd.batchResourceID],words,inspect));
        auto &slot=gpu.clients->slots[as.lane];
        auto ring=static_cast<uint32_t *>(board.allocs[11].cpu)+page/2+as.lane*Contexts::stride/4;
        auto start=ring+((slot.tail+ringBytes-(cmd.engine==XeMICopy ? 96:128))%ringBytes)/4;
        uint64_t address=0x123410000000ull+cmd.batchResourceID*0x100000;
        assert(start[0]==0x18800101 && start[1]==uint32_t(address) && start[2]==address>>32);
        assert(as.complete(gpu,slot.last));
        engines|=1u<<cmd.engine;
    }
    assert(engines==7 && fgetc(f)==EOF && !ferror(f) && !fclose(f) && as.close(gpu));
    puts("XeMTLNative -> XeBatchExec -> AddressSpace + Contexts: 7/7 BBS and completions passed");
}
static void genericExec(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    auto &a=*owner.clientSpace(1),&b=*owner.clientSpace(2);
    auto &bank=*gpu.clients;
    auto stamps=static_cast<uint32_t *>(board.boot.stamps().cpu);
    constexpr uint64_t va=0xabcd10000000ull;
    uint32_t id=0,second=0;
    assert(a.open(5) && a.open(6) && b.open(5) && b.open(6));
    assert(a.bind(va,0x20000000,65536,id) && b.bind(va,0x30000000,65536,second));
    for (unsigned i=1;i<300;++i) {
        uint32_t extra=0;
        assert(a.bind(va+i*65536,0x20000000+i*65536,65536,extra) && extra!=id);
    }
    int local,foreign;
    int *prepared[]={&local};
    auto lookup=[&](unsigned key,void **out){ *out=key==7 ? &local:&foreign; return key!=0; };
    assert(preparedBatch(7,prepared,1,lookup)==0 && preparedBatch(8,prepared,1,lookup)==1);
    uint32_t words[]={0,0,0x12345678,XeMIEnd};
    auto inspect=[](void *p,unsigned offset,unsigned bytes,uint32_t &end) {
        if (offset+bytes>16) return false;
        end=static_cast<uint32_t *>(p)[(offset+bytes)/4-1];
        return true;
    };
    XeBatchExec cmd{XeBatchExecOpcode,24,XeMIRender,7,8,8};
    a.familyStamp=1;
    auto reject=[&](XeBatchExec bad,uint32_t handle) {
        assert(!a.dispatchExec(gpu,bad,handle,words,inspect) && !a.inFlight());
    };
    reject(cmd,99999);
    auto bad=cmd; bad.batchOffset=4; reject(bad,id);
    bad=cmd; bad.engine=3; reject(bad,id);
    bad=cmd; bad.batchOffset=UINT32_MAX-7; reject(bad,id);
    bad=cmd; bad.batchBytes=4; reject(bad,id);
    bad.batchBytes=0; reject(bad,id);
    bad.batchBytes=6; reject(bad,id);
    bad=cmd; bad.bytes=20; reject(bad,id);
    assert(board.registrations.empty());
    auto submit=[&](AddressSpace &as,unsigned engine,unsigned event) {
        cmd.engine=engine;
        as.familyStamp=event;
        assert(as.dispatchExec(gpu,cmd,&as==&a ? id:second,words,inspect));
        auto &s=bank.slots[as.lane];
        auto ring=static_cast<uint32_t *>(board.allocs[11].cpu)+page/2+as.lane*Contexts::stride/4;
        auto start=ring+((s.tail+ringBytes-(engine==XeMICopy ? 96:128))%ringBytes)/4;
        assert(start[0]==0x18800101 && start[1]==uint32_t(va+8) && start[2]==va>>32);
        assert(!as.entry(PPGTT::batchVA));
        return s.last;
    };
    auto r1=submit(a,XeMIRender,1); int render=a.lane;
    auto c=submit(a,XeMICompute,2); int compute=a.lane;
    auto copy=submit(a,XeMICopy,3);
    auto r2=submit(a,XeMIRender,4);
    auto other=submit(b,XeMICompute,5);
    assert(a.lane==render && bank.slots[render].count==2 && board.registrations.size()==4);
    assert(!a.remove(id) && !a.complete(gpu,r2) && !a.complete(gpu,other));
    assert(b.complete(gpu,other) && a.complete(gpu,copy) && !stamps[0]);
    assert(a.complete(gpu,r1) && stamps[0]==1 && !a.complete(gpu,r1));
    assert(a.complete(gpu,c) && stamps[0]==3 && a.complete(gpu,r2) && stamps[0]==5);
    board.stalledID=Contexts::first+compute;
    auto first=submit(a,XeMICompute,6),last=submit(a,XeMICompute,7);
    auto healthy=submit(a,XeMICopy,8);
    assert(a.timeout(gpu,first) && !a.complete(gpu,last) && bank.slots[compute].state==Contexts::Banned);
    assert(a.complete(gpu,healthy) && stamps[0]==8 && gpu.ready() && !a.inFlight());
    uint32_t queued[Contexts::depth];
    for (unsigned n=0;n<Contexts::depth;++n) queued[n]=submit(a,XeMIRender,9+n);
    a.familyStamp=9+Contexts::depth;
    assert(!a.dispatchExec(gpu,cmd,id,words,inspect));
    for (auto t:queued) assert(a.complete(gpu,t));
    assert(stamps[0]==8+Contexts::depth && !a.inFlight());
    submit(a,XeMICopy,9+Contexts::depth);
    submit(a,XeMIRender,10+Contexts::depth);
    assert(a.close(gpu) && b.close(gpu) && a.tables()==1 && b.tables()==1 && !bank.busy());
    puts("XeBatchExec V1: 300 resources, 48-bit BBS on RCS/CCS/BCS, coalesced IRQ, ordered events and isolated TDR passed");
}
static void multi(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    auto &bank=*gpu.clients;
    auto root=[&](unsigned i){ return owner.clientSpace(i)->root(); };
    for (unsigned i=1;i<Contexts::capacity;++i)
        assert(bank.open(i,i%2 ? Contexts::Render:Contexts::Compute,root(i))==int(i));
    assert(bank.open(99,Contexts::Render,root(0))<0);
    assert(bank.open(7,Contexts::Display,root(0))==0);
    assert(bank.open(8,Contexts::Display,root(0))<0 && bank.refused==2);
    assert(!bank.submit(0,1,1));
    board.stalledID=Contexts::first+1;
    assert(bank.submit(1,1,1) && !bank.retire(1,1,1) && !gpu.sleep());
    std::mutex gate;
    auto worker=[&](unsigned i) {
        for (unsigned t=1;t<=2048;t++) {
            auto client=i ? i:7;
            {
                std::lock_guard<std::mutex> guard(gate);
                assert(bank.submit(i,client,t) && !bank.submit(i,client,t+1));
                if (!i && t==512) {
                    assert(bank.revoke(1,1,true) && !bank.submit(1,1,2));
                    assert(board.deregistrations==std::vector<unsigned>{Contexts::first+1});
                }
            }
            std::lock_guard<std::mutex> guard(gate);
            assert(!bank.retire(i,client,t+1) && bank.retire(i,client,t));
        }
    };
    std::thread app(worker,3),compute(worker,2);
    worker(0);
    app.join(); compute.join();
    for (unsigned i:{0u,2u,3u}) {
        auto &s=bank.slots[i];
        assert(!s.tail && s.submissions==2048 && s.bells==2051 && !s.resets);
    }
    assert(bank.slots[1].resets==1 && gpu.sleep());
    board.registrations.clear();
    assert(gpu.resume(owner.boot,owner.space->root()) && gpu.guc.receive() && gpu.activate());
    std::vector<unsigned> expected{Contexts::first};
    for (unsigned i=2;i<Contexts::capacity;++i) expected.push_back(Contexts::first+i);
    assert(board.registrations==expected && bank.restored==Contexts::capacity-1);
    assert(!bank.submit(0,7,2048) && bank.submit(0,7,2049) && bank.retire(0,7,2049));
    board.lostAck=Contexts::first+2;
    assert(bank.submit(2,2,2049) && !bank.revoke(2,2,true) && !bank.revoke(2,2,false));
    assert(bank.submit(0,7,2050) && bank.retire(0,7,2050));
    auto &ct=*owner.boot.ct;
    for (uint32_t word:{2u,0x90004600u,board.lostAck}) {
        ct.g2h[ct.rx.tail]=word;
        ct.rx.tail=(ct.rx.tail+1)&32767;
    }
    auto &r=board.regs;
    r[0x190008]|=1;
    r[0x190010]=r[0x190018]=1;
    r[0x190060]=0x80048000;
    assert(interrupt(board.mmio(),gpu,*owner.space,{}) && ct.rx.head==ct.rx.tail);
    assert(bank.revoke(1,1,false) && bank.open(9,Contexts::Compute,root(1))==1);
    assert(bank.slots[2].state==Contexts::Quarantined);
    assert(bank.submit(0,7,2051) && bank.revoke(0,7,true));
    assert(!bank.retire(0,7,2051) && bank.submit(0,7,2052) && bank.retire(0,7,2052));
    puts("32 GuC slots, 6144 concurrent stamps, 12 ring wraps, isolated TDR, 31 ordered rebinds, lost ACK quarantined");
}

static void isolatedFlips(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    auto &ws=*owner.clientSpace(0);
    auto &app=*owner.clientSpace(1);
    auto &bank=*gpu.clients;
    ws.display=true;
    assert(ws.dedicated && app.dedicated && ws.root()!=app.root());
    Continuous display(board,gpu,ws);
    uint32_t handle=0;
    assert(app.open(5) && app.open(6) && app.bind(0x400000,0x800000,65536,handle));
    board.stalledID=Contexts::first+1;
    XeKernelCommand cmd{2,sizeof(cmd),0};
    auto submit=[&] {
        return app.dispatch(gpu,handle,&cmd,sizeof(cmd),nullptr,
            [](void *,uint64_t,uint64_t)->uint64_t { assert(false); return 0; });
    };
    // Application and display share the global fence sequence, not rings.
    assert(submit() && app.inFlight()==1 && !app.complete(gpu,1));
    for (unsigned n=2;n<=601;n++) {
        if (n==301) assert(app.timeout(gpu,1) && gpu.ready());
        assert(display.frame(n,1)==n && ws.lane==0 && app.lane==1);
    }
    assert(!submit() && app.close(gpu) && board.boot.handBack() && ws.close(gpu));
    assert(bank.slots[0].state==Contexts::Free && bank.slots[1].state==Contexts::Free);
    puts("600/600 isolated Tile4 flips across application TDR, 0 missed, 0 late, 0 skipped");
}
