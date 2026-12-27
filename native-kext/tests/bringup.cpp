// SPDX-License-Identifier: MIT
#include "Sim.hpp"
#include "PowerSim.hpp"
#include "../XeGraphics/hw/Reserve.hpp"
#include "../XeGraphics/core/Resource.hpp"
#include "../XeFramebuffer/core/Transaction.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
using namespace xe;
using namespace xe::mtl;

struct Board : Sim {
    std::vector<uint64_t> gsm=std::vector<uint64_t>((0x4000000+offset[Count])/page);
    Window w{gsm.data()+0x4000000/page,0x4000000,offset[Count]};
    ReservationOwner provider;
    GuCBoot &boot=provider.boot;
    unsigned maps=0, barFault=0;
    Block allocs[9]{};
    unsigned calls=0,live=0,fail=0;
    bool power=false;
    unsigned shutdownFault=0, upload=136;
    enum Fault { none, wake, gt, size, base, dma, ready, klv, enable } fault=none;
    XeMMIO mmio() {
        return {this,Sim::read,[](void *p,uint32_t r,uint32_t v){
            auto &s=*static_cast<Board *>(p);
            assert(s.power);
            Sim::write(p,r,v);
            if (r==0xa188 && s.fault==wake) s.regs[0xdfc]=0;
            if (r==0x941c && s.fault!=gt) {
                assert(s.regs[0xdfc] && s.regs[0xd84]);
                s.regs[r]=0;
                s.regs[0xc000]=1;
            }
            if ((r==0xc050 && s.fault!=size)||(r==0xc340 && s.fault!=base)) s.regs[r]|=1;
            if (r==0xc314 && (v&1)) {
                assert(s.regs[0xc300]==s.w.address(CSS) && s.regs[0xc310]==s.upload);
                assert(s.regs[0xc194]==s.w.address(ADS)>>11 && s.regs[0xc198]==0x7d550008);
                if (s.fault==dma) s.regs[r]=1;
                if (s.fault==ready) s.regs[0xc000]=0;
            }
            if (r!=0x1901f0 || s.fault==klv) return;
            auto &flag=s.regs[0x190240];
            if (flag==0x508) flag=0xf0000001;
            else if (flag==0x4509) flag=0xf0000000;
            else s.consume();
        },[](unsigned){}};
    }
    void consume() {
        auto &ct=*static_cast<CTMemory *>(allocs[7].cpu);
        auto msg=ct.h2g+ct.tx.head+1;
        auto id=msg[1];
        if (*msg==0x20004502) {
            assert(msg[2]==1 || msg[2]==2);
            bool compute=msg[2]==2;
            assert(msg[3]==(compute?4:0));
            assert(msg[10]==((w.address(compute?Compute:Render)+ringBytes)|0x119));
        } else if (*msg==0x20001001) {
            if (fault!=enable) {
                auto out=ct.g2h+ct.rx.tail;
                out[0]=3; out[1]=0x90001002; out[2]=id; out[3]=1;
                ct.rx.tail+=4;
            }
        } else {
            assert(*msg==0x20001000 && id==1);
            auto ring=static_cast<uint32_t *>(allocs[1].cpu);
            assert(ring[1]==0x10400002 && ring[2]==w.address(StampPage)+64 && ring[5]==0x01000000);
            assert(ring[(ringBytes+page)/4+7]==32);
            static_cast<uint32_t *>(boot.stamps().cpu)[16]=ring[4];
        }
        ct.tx.head=ct.tx.tail;
    }
    Allocator allocator() {
        return {this,[](void *p,XeMMIO &io){
            auto &s=*static_cast<Board *>(p); io=s.mmio(); return s.power;
        },[](void *){},[](void *p,unsigned n)->Block {
            auto &s=*static_cast<Board *>(p);
            unsigned i=s.calls++;
            assert(i<9);
            if (s.fail==i+1) return {};
            void *cpu=nullptr;
            assert(!posix_memalign(&cpu,page,n));
            ++s.live;
            return s.allocs[(i+8)%9]={cpu,cpu,0x123400000000ull+((i+8)%9)*0x2000000,n};
        },[](void *p,Block b){
            auto &s=*static_cast<Board *>(p); assert(s.live); --s.live; free(b.ref);
        },[](void *p,Block b,uint32_t a){ return static_cast<Board *>(p)->boot.pin(b,a); },
          [](void *p,Block b,uint32_t a){ static_cast<Board *>(p)->boot.unpin(b,a); }};
    }
    void run(const char *path=nullptr) {
        assert(!pciReady(0x7d558086,0,8u<<20));
        assert(!pciReady(0x7d558086,2,8u<<20));
        assert(!pciReady(0x7d558086,6,4096));
        assert(!pciReady(0xffffffff,6,8u<<20));
        power=pciReady(0x7d558086,6,8u<<20);
        assert(power);
        uint32_t css[130]={6,225,0,0,0x8086,0,227,96,96,1};
        css[16]=0x463500;
        css[30]=0x810000;
        std::vector<uint8_t> data;
        if (path) {
            std::ifstream file(path,std::ios::binary);
            data.assign(std::istreambuf_iterator<char>(file),{});
            Firmware fw{};
            assert(parseFirmware(data.data(),data.size(),false,fw) && fw.version==0x463500);
            upload=fw.upload;
            printf("GuC CSS 70.53.0: %zu bytes, DMA %u bytes (simulated)\n",data.size(),upload);
        }
        Boot image{};
        Block pixels{this,nullptr,0x200000000ull,pixelBytes};
        XeHardwareOwner owner;
        Apertures bars{this,[](void *p,XeMMIO &io,volatile uint64_t *&base) {
            auto &b=*static_cast<Board *>(p);
            ++b.maps; io=b.mmio(); base=b.gsm.data();
            return b.barFault!=1;
        },[](void *p)->uint64_t {
            auto &b=*static_cast<Board *>(p);
            ++b.maps; return b.barFault==2?0:8u<<20;
        },[](void *p){ static_cast<Board *>(p)->maps=0; }};
        if (barFault==3) css[16]++;
        if (barFault==4) w.gsm[42]=1;
        bool ok=provider.XeReserveMTL7D55V1(bars,allocator(),0x7d558086,6,w.base,w.bytes,pixels,
                    path?data.data():reinterpret_cast<uint8_t *>(css),path?unsigned(data.size()):sizeof(css)) &&
                provider.XeAcquireMTL7D55V1(8,image) && owner.acquire(allocator(),image);
        if (barFault==4) { assert(w.gsm[42]==1); w.gsm[42]=0; }
        if (ok) {
            Graphics gpu(mmio());
            DualGT domains;
            bool cycles=!shutdownFault && fault==none;
            if (cycles) assert(gpu.attachPower(domains.lease));
            ok=gpu.start(owner.boot);
            if (ok) {
                assert(gpu.compute.state()==GuCTransport::ready && gpu.guc.receive());
                if (cycles) assert(gpu.activate());
                execute(gpu,*owner.space,1);
                if (cycles) for (unsigned i=0;i<30;i++) {
                    assert(gpu.sleep() && !boot.scanout() && !w.gsm[0]);
                    assert(owner.space->renew() && gpu.resume(owner.boot,owner.space->root()));
                    assert(!static_cast<uint32_t *>(boot.stamps().cpu)[16]);
                    assert(gpu.compute.state()==GuCTransport::ready && gpu.guc.receive() && gpu.activate());
                    regs[0x70040]=0;
                    execute(gpu,*owner.space,i+2);
                }
                if (shutdownFault) {
                    if (shutdownFault==1) fault=gt;
                    else regs[0x701ac]=w.address(DPT);
                    assert(!gpu.stop() && boot.quarantined() && !boot.scanout());
                    owner.release();
                    assert(live==9 && w.gsm[0] && !boot.release());
                    fault=none;
                    regs[0x701ac]=0x100000;
                    assert(boot.retryStop());
                } else assert(gpu.stop());
            }
        }
        assert(ok==(!fail && !barFault && fault==none));
        owner.release();
        assert(provider.release() && !maps && !live && !regs[0xdfc] && !regs[0xd84]);
        for (auto entry:gsm) assert(!entry);
        power=false;
    }
    void execute(Graphics &gpu, AddressSpace &as, unsigned expected) {
        auto &a=*static_cast<AdsBlob *>(allocs[0].cpu);
        assert(a.header.priv==w.address(ADS)+0x6000 && a.header.policies==w.address(ADS)+4572);
        assert(a.policy.valid && a.info.map[4][0]==0 && a.info.map[4][1]==32 && a.info.masks[0]==1);
        for (unsigned i=1;i<=2;++i) {
            auto regs=static_cast<uint32_t *>(allocs[i].cpu)+(ringBytes+page)/4;
            assert(regs[2]==(i==1?0x2244:0x1a244) && regs[0x31]==0x1234 &&
                   regs[0x33]==0xc000000 && regs[11]==0x3001);
        }
        auto dpt=static_cast<uint64_t *>(allocs[3].cpu);
        assert(dpt[0]==0x20000200000001ull && !dpt[90] && dpt[128]==dpt[0]+90*page);
        assert(dpt[59*128+89]==dpt[0]+pixelBytes-page && !dpt[7679]);
        assert(w.gsm[offset[DPT]/page]==pte(allocs[3].pa,3));
        assert(as.open(5) && as.open(6) && as.open(8));
        Resource res;
        assert(res.prepare(as,this,0x100000,page,{this,[](void *,unsigned){return true;},
            [](void *,unsigned)->uint64_t{return 0x300000;},[](void *){}}));
        XeKernelCommand cmd{};
        cmd.bytes=sizeof(cmd);
        cmd.opcode=2;
        auto stage=[](void *p,uint64_t root,uint64_t token){
            return static_cast<GuCBoot *>(p)->stage(root,token);
        };
        assert(res.submit(gpu,this,&cmd,&cmd+1,&boot,stage));
        auto token=static_cast<uint32_t *>(boot.stamps().cpu)[16];
        assert(token==expected && as.complete(gpu,token) && res.complete(this));
        assert(res.close(as,gpu));
        regs.insert({{0x60000,(3249u<<16)|2879},{0x6000c,(2047u<<16)|1919},
            {0x70008,0xc0000000},{0x60400,0x8a100006},{0x60410,0x41},{0x70030,0x01000020},
            {0x70180,0x84000008},{0x7019c,0x100000},{0x701ac,0x100000}});
        uint64_t done=0;
        Transaction tx(mmio(),&done,[](void *p,uint64_t n){*static_cast<uint64_t *>(p)=n;});
        assert(tx.vblank(1,PanelMode::frameNs)==Panel::Result::Idle);
        assert(tx.submitTransaction(token,boot.scanout(),500,true));
        assert(tx.produced(token,PanelMode::frameNs+100));
        assert(regs[0x70188]==90 && regs[0x7019c]==w.address(DPT) && !done);
        regs[0x701ac]=regs[0x7019c]; regs[0x70040]=2;
        assert(tx.vblank(2,2*PanelMode::frameNs)==Panel::Result::Latched && done==token);
        // Simulated hand-back to the boot surface before releasing display pages.
        regs[0x701ac]=regs[0x7019c]=0x100000;
    }
};
int main(int argc,char **argv) {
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
    for (unsigned i=1;i<=9;++i) { Board s; s.fail=i; s.run(); }
    for (auto f:{Board::wake,Board::gt,Board::size,Board::base,Board::dma,
                 Board::ready,Board::klv,Board::enable}) { Board s; s.fault=f; s.run(); }
    for (unsigned i=1;i<=2;++i) { Board s; s.shutdownFault=i; s.run(); }
    b.run(argc>1?argv[1]:nullptr);
    puts("7D55 simulated GT0/GGTT/ADS/DMA/CCS0+RCS0/CT/stamp/Tile4 DPT latch/stop, 30 reboots of GuC, 23 faults, 0 live blocks");
}
