// SPDX-License-Identifier: MIT
#include "Board.hpp"
#include "Contexts.inc"
#include "Batch.inc"
#include "Dpt.inc"
#include "DeepIdle.inc"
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
    assert(!r[0x44408] && !r[0x44418] && (r[0x44404]&1) && (r[0x44414]&1));
    assert((r[0x1900e8]&0x80008000)==0x80008000 && (r[0x190090]&0x10000));
    assert(routes.enable(sim.io()) && routes.enabled() && !routes.enable(sim.io()));
    routes.disable(sim.io());
    assert(!routes.enabled());
    assert(r[0x190008]==0x80000000 && !r[0x1900e8] && !r[0x44404]);
    r[0x190008]=0;
    r[0x190018]=1;
    r[0x190060]=0;
    assert(!routes.prepare(sim.io()) && r[0x190018]==1 && !r[0x190008]);
    r[0x190060]=0x80020001; // foreign engine must remain untouched
    assert(!routes.prepare(sim.io()) && r[0x190060]==0x80020001 && r[0x190018]==1);
}

int main(int argc,char **argv) {
    dirtyIRQ();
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
                 Board::ready,Board::klv,Board::enable,Board::mediaWake,Board::mediaDMA,Board::mediaReply}) { Board s; s.fault=f; s.run(); }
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
        assert(board.execute(gpu,*owner.space,1)==1);
        assert(board.regs[0x60420]==1u<<31 && board.regs[0x60400]==0x8a000006);
    });
    puts("Huawei Boot #2 GOP8 simulation: stride 0x3a7400b4 -> 180, 5400 pages at 0xfea00000 -> 0x4000800000, fixed RR, BGRA8 Tile4 latch + handback");
    b.run(argc>1?argv[1]:nullptr);
    puts("7D55 simulated GOP/GT0+GT1/SLPC/IRQ/GGTT/ADS/DMA/CCS0+RCS0/CT/stamp/Tile4 DPT latch/stop, 30 reboots of GuC, 29 startup/stop faults + IRQ timeout, 0 live blocks");
}
