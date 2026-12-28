// SPDX-License-Identifier: MIT
#include "Continuous.hpp"
#include <thread>
#include <mutex>
static void multi(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    auto &bank=*gpu.clients;
    auto root=[&](unsigned i){ return owner.clientSpace(i)->root(); };
    for (unsigned i=1;i<Contexts::capacity;++i)
        assert(bank.open(i,i%2 ? Contexts::Render:Contexts::Compute,root(i))==int(i));
    assert(bank.open(9,Contexts::Render,root(0))<0);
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
    assert((board.registrations==std::vector<unsigned>{4,6,7,8,9}) && bank.restored==5);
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
    puts("6 GuC slots, 6144 concurrent stamps, 12 ring wraps, isolated TDR, 5 ordered rebinds, lost ACK quarantined");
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
