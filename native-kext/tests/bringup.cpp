// SPDX-License-Identifier: MIT
#include "Board.hpp"
#include "Contexts.inc"
#include "Batch.inc"
#include "Dpt.inc"
#include "DeepIdle.inc"
static void coldGsm() {
    constexpr unsigned n=GsmScan::pages;
    constexpr uint64_t gop=0x800000;
    std::vector<uint64_t> p(n+16);
    GsmScan scan;
    auto safe=[&] {
        scan.sample(p.data(),0x400000);
        return scan.acceptable(p[0],gop);
    };
    assert(safe());
    for (auto &v:p) v=0x5000002;
    assert(safe());
    for (auto &v:p) v=gop+GOP::bytes-page+2;
    assert(!safe());
    for (auto &v:p) v=pte(0x3000000,3);
    assert(!safe() && scan.validPresent==n);
    for (unsigned i=0;i<n;++i) p[i]=i<n/2 ? 1ull<<54 : 0;
    assert(!safe() && scan.invalidHigh==n/2);
    p[n/2]=1ull<<63;
    assert(safe());
    p[n-1]=1ull<<55;
    p[15]=0x3000003;
    assert(!safe() && scan.validPresent==1 && scan.invalidHigh>n/2);
    unsigned budget=n;
    assert(!scan.sample(p.data(),0x400000,&budget) && budget==n-16 && scan.validPresent==1);
    p[15]=0;
    assert(!scan.sample(p.data(),0x400000,&budget) && !budget); // never accept partial evidence
    budget=n;
    assert(scan.sample(p.data(),0x400000,&budget) && !budget && scan.acceptable(p[0],gop));
}
static void dirtyIRQ() {
    Sim sim;
    auto &r=sim.regs;
    r[0x71008]=0xc0000000;
    r[0x190008]=0x80000001;
    r[0x190010]=0x10003;
    r[0x190018]=1;
    r[0x19001c]=2;
    r[0x190060]=0x80048000;
    r[0x190064]=0x81048000;
    r[0x44408]=r[0x44418]=1;
    Routes routes;
    assert(!routes.enabled() && routes.prepare(sim.io()) && !routes.enabled());
    assert(!r[0x190008] && !r[0x190010] && !r[0x190018] && !r[0x19001c]);
    assert(!r[0x190060] && !r[0x190064]); // W1C must include the selected vector
    assert(!r[0x44408] && !r[0x44418] && (r[0x44404]&1) && (r[0x44414]&1));
    assert((r[0x1900e8]&0x80008000)==0x80008000 && (r[0x190090]&0x10000));
    assert(routes.enable(sim.io()) && routes.enabled() && !routes.enable(sim.io()));
    assert(routes.last.reg==0x190008 && routes.last.value==0x80000000);
    routes.disable(sim.io());
    assert(!routes.enabled());
    assert(r[0x190008]==0x80000000 && !r[0x1900e8] && !r[0x44404]);
    r[0x190008]=0;
    assert(routes.prepare(sim.io()));
    r[0x44200]=1u<<20;
    assert(!routes.enable(sim.io()) && !routes.enabled() && !r[0x190008] && routes.last.reg==0x44200);
    r[0x44200]=0;
    r[0x190018]=1;
    r[0x190060]=0;
    assert(!routes.prepare(sim.io()) && r[0x190018]==1 && !r[0x190008]);
    assert(routes.last.reg==0x190060 && !routes.last.value);
    r[0x190060]=0x80020001; // foreign engine must remain untouched
    assert(!routes.prepare(sim.io()) && r[0x190060]==0x80020001 && r[0x190018]==1);
    assert(routes.last.reg==0x190060 && routes.last.value==0x80020001);
}

static void foreignIRQ() {
    Sim sim;
    auto &r=sim.regs;
    Graphics gpu(sim.io());
    AddressSpace space(0x100000);
    Events events{};
    // No display consumer (parked framebuffer).
    for (unsigned master:{4u,0x10000u}) {
        Routes routes;
        r.clear();
        assert(routes.enable(sim.io()));
        unsigned calls=0;
        auto dispatch=[&] { ++calls; return interrupt(sim.io(),gpu,space,events); };
        routes.dispatch(sim.io(),dispatch); // spurious MSI with no pending tile
        assert(routes.enabled() && calls==1);
        r[0x190008]=1;
        r[0x190010]=master;
        r[0x44200]=0x80010000;
        r[0x44408]=1;
        routes.dispatch(sim.io(),dispatch);
        routes.dispatch(sim.io(),dispatch);
        assert(!routes.enabled() && !r[0x190008] && calls==2);
        assert(r[0x44408]==1 && r[0x190010]==(master&4));
    }
    // DE_CTL loses summary bits while masked in this model. The leaf
    // readback must still block re-arm, including queued workloop entries.
    for (unsigned bits:{5u,~0u,1u}) {
        r.clear();
        Routes routes;
        auto io=sim.io();
        assert(routes.enable(io));
        if (bits==1) io.store=[](void *ctx,uint32_t reg,uint32_t value) {
            if (reg!=0x44408) Sim::write(ctx,reg,value);
        };
        DisplayEdges edges;
        events.display=&edges;
        r[0x190008]|=1;
        r[0x190010]=1u<<16;
        r[0x44200]=0x80010000;
        r[0x44408]=bits;
        unsigned calls=0;
        auto dispatch=[&] { ++calls; return interrupt(io,gpu,space,events); };
        routes.dispatch(io,dispatch);
        routes.dispatch(io,dispatch);
        assert(calls==1 && !routes.enabled() && !r[0x190008]);
        assert(r[0x44408]==(bits==5 ? 4u:bits));
        assert(edges.primary==(bits!=~0u));
    }
    events.display=nullptr;
    r[0x190008]=2;
    assert(!interrupt(sim.io(),gpu,space,events) && r[0x190008]==2);
}
static void repeatedIRQ(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    auto io=board.mmio();
    auto &r=board.regs;
    DisplayEdges edges;
    Events events{};
    events.display=&edges;
    events.ctx=&board;
    events.media=[](void *p){ return static_cast<Board *>(p)->boot.mediaIRQ(); };
    auto handle=[&] { return interrupt(io,gpu,*owner.space,events); };
    for (unsigned frame=1;frame<=240;++frame) {
        r[0x190008]|=1;
        r[0x190010]=0x10000;
        if (frame%16==0 || frame==2) {
            r[0x190010]|=3;
            r[0x190018]=r[0x19001c]=1;
            r[0x190060]=0x80048000;
            r[0x190064]=0x81048000;
        }
        r[0x44200]=0x80010000;
        r[0x44408]=1;
        r[0x70040]=frame;
        assert(handle() && edges.primary && edges.frame==frame);
        assert(r[0x190008]==0x80000000 && !r[0x190010] && !r[0x190018] &&
               !r[0x19001c] && !r[0x44408] && r[0x44200]==0x80000000);
        assert(!handle() && !edges.any() && r[0x190008]==0x80000000);
    }
    // An unexpected event must stay visible and cannot retrigger the MSI.
    auto &ct=*owner.boot.ct;
    auto head=ct.rx.head;
    assert(ct.rx.tail==head);
    ct.g2h[head]=1;
    ct.g2h[(head+1)&32767]=0x90008005;
    ct.rx.tail=(head+2)&32767;
    r[0x190008]|=1;
    r[0x190010]=r[0x190018]=1;
    r[0x190060]=0x80048000;
    assert(!handle() && ct.rx.head==head && !r[0x190008]);
    ct.rx.tail=head;
}
static void scatteredPages() {
    auto pageOf=[](Block b,unsigned i)->uint64_t { return b.pa+2ull*i*page; };
    std::vector<uint64_t> dpt(dptBytes/8);
    Block table{&dpt,dpt.data(),4096,dptBytes},pixels{&dpt,nullptr,0x200000,pixelBytes};
    assert(tile4(table,pixels,11520,pageOf));
    assert(dpt[89]==pte(pageOf(pixels,89),2) && !dpt[90] && dpt[128]==pte(pageOf(pixels,90),2));
    assert(!tile4(table,pixels,11520,[](Block,unsigned i)->uint64_t {
        return i==5399 ? 1ull<<46 : (i+1)*page;
    }));
    Board board;
    board.w.pageOf=pageOf;
    assert(board.w.change(CSS,table,true) && board.w.gsm[1]==pte(3*page,3));
    assert(board.w.change(CSS,table,false));
    board.w.pageOf=[](Block,unsigned i)->uint64_t { return i==3 ? 0 : (i+1)*page; };
    assert(!board.w.change(CSS,table,true) && !board.w.gsm[0]);
}

int main(int argc,char **argv) {
    coldGsm();
    dirtyIRQ();
    foreignIRQ();
    scatteredPages();
    Board irq;
    irq.run(nullptr,repeatedIRQ);
    layouts();
    poolLimits();
    if (getenv("XE_BATCH_FIXTURES")) { Board batchBoard; batchBoard.run(nullptr,encoded); }
    if (getenv("XE_REFLECTED_FIXTURES")) { Board reflected; reflected.run(nullptr,reflectedBatches); }
    Board admissionBoard; admissionBoard.run(nullptr,batches);
    Board idle; idle.run(nullptr,deep_idle::run);
    Board provider; provider.run(nullptr,providerHandoff);
    Board sharedBoard; sharedBoard.run(nullptr,handoff);
    Board flips; flips.run(nullptr,isolatedFlips);
    Board multiBoard; multiBoard.run(nullptr,multi);
    Board genericBoard; genericBoard.run(nullptr,genericExec);
    if (getenv("XE_METAL_REPLAY")) { Board metal; metal.run(nullptr,replayMetal); }
    Sim transient;
    auto io=transient.io();
    io.store=[](void *p,uint32_t reg,uint32_t value) {
        auto &s=*static_cast<Sim *>(p);
        Sim::write(p,reg,value);
        if (s.writes.size()==1) s.regs[0xdfc]=0;
    };
    Forcewake wake(io);
    assert(wake.acquire(0) && wake.release(0));
    assert(transient.writes==std::vector<uint32_t>({0xa188,0xa278,0xa188,0xa188,0xa278,0xa278,0xa188}));
    assert(pte((1ull<<48)-4096,3)==0x30fffffffff001ull);
    assert(!pte(1ull<<48,0) && !pte(1,1) && !pte(4096,4));
    uint32_t desc=0;
    std::vector<uint32_t> image((ringBytes+contextBytes)/4);
    Block storage{&image,image.data(),page,image.size()*4};
    assert(!lrc(storage,page,0,0,0,0,desc));
    assert(!lrc(storage,page,page,4,0,4,desc));
    assert(!lrc(storage,page,page,0,ringBytes,0,desc));
    assert(!lrc(storage,page,page,1,0,0,desc));
    assert(lrc(storage,page,page,4,4,16,desc) && desc==0x5119);
    auto regs=image.data()+(ringBytes+page)/4;
    assert(regs[5]==4 && regs[7]==16 && regs[9]==page);
    Block pix{&image,nullptr,0x200000,pixelBytes};
    assert(!tile4(storage,pix,11519));
    pix.length-=page;
    assert(!tile4(storage,pix,11520));
    pix.length+=page;
    pix.pa=1ull<<46;
    assert(!tile4(storage,pix,11520));
    Board b;
    Block block{&b,nullptr,4096,8192};
    assert(b.w.change(MediaCT,block,true));
    auto media=b.w.gsm+offset[MediaCT]/page;
    assert(media[0]==pte(block.pa,2));
    media[1]=pte(block.pa+page,3);
    assert(!b.w.change(MediaCT,block,false) && media[0]==pte(block.pa,2));
    media[1]=pte(block.pa+page,2);
    assert(b.w.change(MediaCT,block,false) && !media[0] && !media[1]);
    b.w.gsm[1]=1;
    assert(!b.w.change(CSS,block,true) && !b.w.gsm[0]);
    b.w.gsm[1]=0;
    assert(b.w.change(CSS,block,true) && !b.w.change(CSS,block,true));
    block.pa+=page;
    assert(!b.w.change(CSS,block,false));
    block.pa-=page;
    assert(b.w.change(CSS,block,false));
    for (unsigned i=1;i<=4;++i) { Board s; s.barFault=i; s.run(); }
    for (unsigned i=1;i<=12;++i) { Board s; s.fail=i; s.run(); }
    for (auto f:{Board::wake,Board::gt,Board::size,Board::base,Board::dma,
                 Board::ready,Board::klv,Board::enable,Board::primaryTimeout,Board::mediaWake,Board::mediaDMA,Board::mediaReply}) { Board s; s.fault=f; s.run(); }
    for (unsigned i=1;i<=2;++i) { Board s; s.shutdownFault=i; s.run(); }
    Board isolated;
    isolated.run(nullptr,[](Board &board,Graphics &gpu,XeHardwareOwner &owner) {
        auto &as=*owner.space;
        uint32_t handle=0;
        assert(as.open(5) && as.open(6) && as.bind(0x400000,0x800000,65536,handle));
        XeKernelCommand cmd{2,sizeof(cmd),0};
        auto submit=[&] {
            return as.dispatch(gpu,handle,&cmd,sizeof(cmd),&board.boot,[](void *p,uint64_t root,uint64_t token){
                return static_cast<GuCBoot *>(p)->stage(root,token);
            });
        };
        assert(submit() && as.timeout(gpu,1) && as.restart(gpu,owner.boot));
        assert(!submit() && gpu.connect(Recovery::Compositor));
        for (unsigned i=0;i<3;i++) {
            assert(submit());
            auto token=gpu.guc.runningToken();
            assert(as.timeout(gpu,token) && as.restart(gpu,owner.boot) && !as.complete(gpu,token));
        }
        auto stats=gpu.recoveryStats();
        assert(stats.faults==3 && stats.recovered==3 && stats.rebuilt==1);
        assert(submit() && as.complete(gpu,gpu.guc.runningToken()) && as.close(gpu));
    });
    Board lost;
    lost.run(nullptr,[](Board &board,Graphics &gpu,XeHardwareOwner &owner) {
        auto &as=*owner.space;
        uint32_t handle=0;
        assert(as.open(5) && as.open(6) && as.bind(0x400000,0x800000,65536,handle));
        XeKernelCommand cmd{2,sizeof(cmd),0};
        assert(as.dispatch(gpu,handle,&cmd,sizeof(cmd),&board.boot,[](void *p,uint64_t root,uint64_t token){
            return static_cast<GuCBoot *>(p)->stage(root,token);
        }));
        board.regs[0x190008]|=1;
        board.regs[0x190010]=board.regs[0x190018]=1;
        board.regs[0x190060]=0; // identity never becomes valid
        assert(!interrupt(board.mmio(),gpu,as,{}) && !board.regs[0x190008]);
        assert(!as.timeout(gpu,2) && as.timeout(gpu,1) && !gpu.ready());
        assert(!as.complete(gpu,1) && as.close(gpu) && as.tables()==1);
    });
    Board huawei;
    huawei.huawei=true;
    huawei.run(argc>1?argv[1]:nullptr,[](Board &board,Graphics &gpu,XeHardwareOwner &owner) {
        assert(gpu.ready() && board.firmware.stride==0x3a7400b4);
        assert(board.diag.ggtt && board.diag.ggttBase==board.w.base && board.diag.invalidHigh==GsmScan::pages);
        assert(board.diag.gt[0].size==0x7f3001 && board.diag.gt[1].offset==0x100003);
        assert(board.diag.gt[0].status==0xf000 && board.diag.gt[1].status==0xf000);
        for (auto r:board.writes) assert(r!=0xc050 && r!=0xc340 && r!=0x38c050 && r!=0x38c340);
        assert(board.execute(gpu,*owner.space,1)==1);
        assert(board.regs[0x60420]==1u<<31 && board.regs[0x60400]==0x8a000006);
    });
    puts("Huawei Boot #2 GOP8 + Boot #3 cold GSM simulation, BIOS-locked 8 MiB GT0/GT1: stride 0x3a7400b4 -> 180, 5400 pages at 0xfea00000 -> 0x4000800000, fixed RR, BGRA8 Tile4 latch + handback");
    b.run(argc>1?argv[1]:nullptr);
    puts("7D55 simulated GOP/GT0+GT1/SLPC/IRQ/GGTT/ADS/DMA/CCS0+RCS0/CT/stamp/Tile4 DPT latch/stop, 30 reboots of GuC, 30 startup/stop faults + IRQ timeout, 0 live blocks");
}
