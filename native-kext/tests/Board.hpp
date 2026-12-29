// SPDX-License-Identifier: MIT
#pragma once
#include "Sim.hpp"
#include "GFX0.hpp"
#include "../XeGraphics/hw/Takeover.hpp"
#include "../XeGraphics/hw/Routes.hpp"
#include "../XeGraphics/hw/Interrupt.hpp"
#include "../XeFramebuffer/hw/VBlank.hpp"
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
    std::vector<uint64_t> gsm=std::vector<uint64_t>(1u<<20);
    Window w{gsm.data()+0x4000000/page,0x4000000,offset[Count]};
    ReservationOwner provider;
    GuCBoot &boot=provider.boot;
    GraphicsDiag diag{};
    unsigned maps=0, barFault=0;
    bool huawei=false;
    GOP firmware{};
    bool hangCompute=false, deferWrites=false;
    unsigned stalledID=0, lostAck=0;
    std::vector<unsigned> registrations, deregistrations;
    Block allocs[12]{};
    std::vector<Block> tables;
    unsigned calls=0,live=0,fail=0;
    bool power=false;
    unsigned shutdownFault=0, upload=136;
    enum Fault { none, wake, gt, size, base, dma, ready, klv, enable, primaryTimeout, mediaWake, mediaReply, mediaDMA } fault=none;
    XeMMIO mmio() {
        return {this,[](void *p,uint32_t r) {
            auto &s=*static_cast<Board *>(p);
            if (r==0x138048 || r==0x138108) ++s.regs[r];
            return s.regs[r];
        },[](void *p,uint32_t r,uint32_t v){
            auto &s=*static_cast<Board *>(p);
            assert(s.power);
            Sim::write(p,r,v);
            if (r==0x7019c && v==s.firmware.surface) s.regs[0x701ac]=v;
            if (r==0xa188 && s.fault==wake) s.regs[0xdfc]=0;
            if (r==0x941c && s.fault!=gt) {
                assert(s.regs[0xdfc] && s.regs[0xd84]);
                s.regs[r]=0;
                s.regs[0xc000]=1;
            }
            if ((r==0xc050 && s.fault!=size)||(r==0xc340 && s.fault!=base)) s.regs[r]|=1;
            if (r==0xa210 || r==0x38a210) {
                bool media=r==0x38a210;
                assert(s.regs[media?0x380dfc:0xdfc] && v==(media?2u:1u));
            }
            assert(r!=0xa090 && r!=0x38a090);
            if (r==0xc314 && (v&1)) {
                assert((s.regs[0x8718]&(1u<<23)) && (s.regs[0xcf30]&8));
                assert(s.regs[0xe49c]==0x2000200 && s.regs[0xe5f0]==0x80008 &&
                       s.regs[0xe4f4]==0x20002 && s.regs[0xe18c]==0x10001);
                for (unsigned base:{0x2000,0x22000,0x1a000}) {
                    assert(s.regs[base+0xc4]==0x3f7e0912);
                    assert(!s.regs.count(base+0x23c));
                }
                assert(s.regs[0xc300]==s.w.address(CSS) && s.regs[0xc310]==s.upload);
                assert(s.regs[0xc194]==s.w.address(ADS)>>11 && s.regs[0xc198]==0x7d550008);
                assert(s.regs[0xc188]==0x400800 && s.regs[0xc18c]==20 && s.regs[0xc190]==64);
                assert(s.regs[0x480c]==2 && s.regs[0x4024]==0x10c && s.regs[0xb020]==0xb000b0);
                assert(s.w.gsm[offset[CT]/page]==pte(s.allocs[7].pa,3));
                if (s.fault==dma) s.regs[r]=1;
                if (s.fault==ready) s.regs[0xc000]=0;
            }
            if (r==0x38a188 && s.fault==mediaWake) s.regs[0x380dfc]=0;
            if (r==0x38941c) { assert(v==8 && s.regs[0x380dfc]); s.regs[r]=0; s.regs[0x38c000]=1; }
            if (r==0x38c050 || r==0x38c340) s.regs[r]|=1;
            if (r==0x38c314 && (v&1)) {
                assert(s.regs[0x388718]&(1u<<23));
                assert(s.regs[0x38c300]==s.w.address(CSS) && s.regs[0x38c194]==s.w.address(MediaADS)>>11);
                if (!s.huawei) assert(s.regs[0x38c050]==0x367001 && s.regs[0x38c340]==0x90003);
                assert(s.regs[0x38c188]==0x400000 && s.regs[0x38c198]==0x7d550008);
                assert(s.regs[0x384808]==12 && s.regs[0x384024]==0x10c && s.regs[0x38b020]==0xb000b0);
                assert(s.w.gsm[offset[MediaADS]/page]==pte(s.allocs[9].pa,2));
                assert(s.w.gsm[offset[MediaCT]/page]==pte(s.allocs[10].pa,2));
                assert(s.w.gsm[offset[PowerPages]/page-1]==pte(s.allocs[10].pa+sizeof(CTMemory)+page,2));
                s.regs[r]=0; s.regs[0x38c000]=s.fault==mediaDMA?0:0xf000;
            }
            if ((r!=0x1901f0 && r!=0x190304) || s.fault==klv) return;
            bool media=r==0x190304;
            auto &flag=s.regs[media?0x190310:0x190240];
            if (flag==0x508) flag=0xf0000001;
            else if (flag==0x4509 || flag==0x5507) flag=0xf0000000;
            else s.consume(media);
        },[](unsigned){}};
    }
    void consume(bool media) {
        auto &ct=*static_cast<CTMemory *>(allocs[media?10:7].cpu);
        auto head=ct.tx.head;
        assert(head<1024 && head!=ct.tx.tail);
        if (!ct.h2g[head]) {
            assert(head>ct.tx.tail);
            while (head<1024) { assert(!ct.h2g[head]); ++head; }
            head=0;
        }
        auto length=ct.h2g[head]&255;
        assert(length>=2 && head+1+length<=1024 && ((head+1+length)&1023)==ct.tx.tail);
        auto msg=ct.h2g+head+1;
        auto id=msg[1];
        auto reply=[&](std::initializer_list<uint32_t> words) {
            auto tail=ct.rx.tail;
            for (auto word:words) {
                assert(tail<32768);
                ct.g2h[tail]=word;
                tail=(tail+1)&32767;
                assert(tail!=ct.rx.head);
            }
            ct.rx.tail=tail;
        };
        if (*msg==0x3003 || *msg==0x3004) {
            assert(regs[media?0x380dfc:0xdfc]);
            if (*msg==0x3004 && media) assert(regs[0x38a210]==2);
            if (*msg==0x3003 && id==2) {
                assert(msg[2]==(media ? w.address(MediaCT)+sizeof(CTMemory) : w.address(PowerPages)));
                auto page=static_cast<uint32_t *>(allocs[media?10:11].cpu)+(media?sizeof(CTMemory)/4:0);
                assert(page[0]==8192); page[1]=3;
            }
            auto header=(msg[-1]&0xffff0000)|1;
            if (media && fault==mediaReply) header^=1u<<16;
            reply({header,0xf0000000});
        } else if (*msg==0x20004502 && msg[2]>=Contexts::first) {
            unsigned i=msg[2]-Contexts::first;
            assert(i<Contexts::capacity && msg[3]==(boot.clients.slots[i].kind==Contexts::Compute ? 4u:
                boot.clients.slots[i].kind==Contexts::Copy ? 3u:0u));
            auto base=w.address(PowerPages)+2*page+i*Contexts::stride;
            assert(msg[10]==((base+ringBytes)|0x119));
            registrations.push_back(msg[2]);
        } else if (*msg==0x2000100b) {
            if (length==4) assert(msg[2]==0x20020001 && msg[3]==1);
            else assert(length==8 && msg[2]==0x20030001 && msg[3]==(id==Contexts::first?1u:2u));
        } else if (*msg==0x20004503) {
            deregistrations.push_back(id);
            if (lostAck!=id) reply({2,0x90004600,id});
        } else if (*msg==0x20001000 && id>=Contexts::first) {
            unsigned i=id-Contexts::first;
            assert(i<Contexts::capacity);
            auto ring=static_cast<uint32_t *>(allocs[11].cpu)+page/2+i*Contexts::stride/4;
            unsigned tail=ring[(ringBytes+page)/4+7];
            assert(tail<ringBytes && !(tail%32));
            auto packet=ring+((tail+ringBytes-32)%ringBytes)/4;
            auto stamps=static_cast<uint32_t *>(boot.stamps().cpu);
            if (boot.clients.slots[i].family) {
                assert(packet[0]==0x10400002 && packet[1]==w.address(StampPage)+Contexts::stamp(i)+4 && packet[4]==0x01000000);
                auto lane=ring+((tail+ringBytes-64)%ringBytes)/4;
                bool copy=boot.clients.slots[i].kind==Contexts::Copy;
                assert(lane[copy]==(copy ? 0x13004002u:0x10400002u));
                assert(lane[1+copy]==w.address(StampPage)+Contexts::stamp(i)+(copy ? 4:0));
                if (id!=stalledID && !deferWrites) {
                    stamps[Contexts::stamp(i)/4]=lane[3+copy];
                    if (boot.clients.slots[i].timestamp) {
                        auto time=ring+((tail+ringBytes-128)%ringBytes)/4;
                        assert(time[0]==0x12480002 && time[1]==0x3a8 &&
                               time[2]==w.address(StampPage)+Contexts::stamp(i)+16 && !time[3]);
                        stamps[Contexts::stamp(i)/4+4]=42;
                    }
                    stamps[Contexts::stamp(i)/4+1]=packet[3];
                }
            } else {
                assert(packet[2]==w.address(StampPage)+Contexts::stamp(i) && packet[5]==0x01000000);
                if (id!=stalledID && !deferWrites && boot.clients.slots[i].waitingOn==Contexts::capacity)
                    stamps[Contexts::stamp(i)/4]=packet[4];
            }
        } else if (*msg==0x20004502) {
            assert(msg[2]>=1 && msg[2]<=3);
            assert(msg[3]==(msg[2]==3 ? 3 : msg[2]==2 ? 4 : 0));
            auto base=w.address(msg[2]==1 ? Render:Compute)+(msg[2]==3 ? copyOffset:0);
            assert(msg[10]==((base+ringBytes)|0x119));
        } else if (*msg==0x20001001) {
            if (fault!=enable && !(id==1 && fault==primaryTimeout)) reply({3,0x90001002,id,msg[2]});
        } else {
            assert(*msg==0x20001000 && id>=1 && id<=3);
            if (id==2 && hangCompute) { ct.tx.head=ct.tx.tail; return; }
            auto ring=static_cast<uint32_t *>(allocs[id==1 ? 1:2].cpu);
            if (id==3) ring+=copyOffset/4;
            unsigned tail=ring[(ringBytes+page)/4+7];
            assert(tail<ringBytes && !(tail%32));
            ring+=((tail+ringBytes-32)%ringBytes)/4;
            unsigned offset=id==1 ? 64 : id==2 ? 256 : 320;
            assert(ring[1]==0x10400002 && ring[2]==w.address(StampPage)+offset && ring[5]==0x01000000);
            static_cast<uint32_t *>(boot.stamps().cpu)[offset/4]=ring[4];
        }
        ct.tx.head=ct.tx.tail;
    }
    Allocator allocator() {
        return {this,[](void *p,XeMMIO &io){
            auto &s=*static_cast<Board *>(p); io=s.mmio(); return s.power;
        },[](void *){},[](void *p,unsigned n,CacheMode cache)->Block {
            auto &s=*static_cast<Board *>(p);
            if (s.calls==12) {
                assert(n==page && cache==CacheMode::Default);
                void *cpu=nullptr;
                assert(!posix_memalign(&cpu,page,n));
                s.tables.push_back({cpu,cpu,0x180000000000ull+s.tables.size()*2*page,n});
                ++s.live;
                return s.tables.back();
            }
            unsigned i=s.calls++;
            assert(i<12);
            constexpr unsigned slots[]={8,0,1,2,3,4,9,10,11,5,6,7};
            assert(cache==(slots[i]==9 ? CacheMode::WriteCombine :
                           slots[i]==10 ? CacheMode::Inhibit : CacheMode::Default));
            if (s.fail==i+1) return {};
            void *cpu=nullptr;
            assert(!posix_memalign(&cpu,page,n));
            ++s.live;
            return s.allocs[slots[i]]={cpu,cpu,0x123400000000ull+(slots[i])*0x2000000,n};
        },[](void *p,Block b){
            auto &s=*static_cast<Board *>(p); assert(s.live);
            if (b.pa>=0x180000000000ull) s.tables[(b.pa-0x180000000000ull)/(2*page)]={};
            --s.live; free(b.ref);
        },[](void *p,Block b,uint32_t a){ return static_cast<Board *>(p)->boot.pin(b,a); },
          [](void *p,Block b,uint32_t a){ static_cast<Board *>(p)->boot.unpin(b,a); }};
    }
    void coldBoot(GOPMemory memory) {
        assert(validRange(gfx0::bar0,gfx0::mmioBytes,false) && validRange(memory.bar,memory.length,true));
        struct Aperture {
            uint64_t address=0,bytes=0;
            static Aperture *withSubRange(Aperture *mem,uint64_t offset,uint64_t size) {
                mem->address=gfx0::bar2+offset;
                mem->bytes=size;
                return mem;
            }
        } aperture;
        auto &g=firmware;
        auto entry=memory.first(g);
        auto range=[&] { return memory.range(&aperture,mmio(),g,entry,1); };
        using Reject=GOPMemory::Reject;
        auto reject=[&](Reject reason) {
            GOP bad{};
            Takeover t;
            uint64_t first=0;
            bool sampled=false;
            auto result=memory.adopt(mmio(),bad,first,[&](bool pages) {
                if (!pages) sampled=true;
                assert(bad.surface==regs[0x7019c] && bad.ctl==regs[0x70180] && first==memory.first(bad));
            });
            assert(result==reason && sampled);
            assert(!range() && (!GOP::probe(DisplayRead::from(mmio()),bad) || !t.choose(bad,memory,mmio())));
        };
        auto p=gsm.data()+g.surface/page;
        for (auto index:{0,2700,5399}) {
            for (auto bit:{1ull,2ull,4096ull,1ull<<52}) {
                p[index]^=bit;
                reject(Reject::Mapping);
                p[index]^=bit;
            }
        }
        for (auto dpa:{0x7ff000ull,0x3000000ull,0xff00000ull,0x4000800000ull}) {
            auto saved=entry;
            entry=dpa|3;
            for (unsigned i=0;i<5400;++i) p[i]=entry+i*page;
            reject(Reject::Mapping);
            entry=saved;
        }
        for (unsigned i=0;i<5400;++i) p[i]=entry+i*page;
        for (auto r:{0x7019c,0x701ac,0x70188,0x60000,0x6000c,0x70190,0x7018c,0x701a4}) {
            regs[r]^=1;
            reject(r==0x7019c || r==0x701ac ? Reject::Probe : Reject::Linear);
            regs[r]^=1;
        }
        for (auto bits:{5u<<10,1u<<9,1u<<20,1u<<24}) {
            regs[0x70180]^=bits;
            reject(Reject::Linear);
            regs[0x70180]^=bits;
        }
        regs[0x70030]^=0x20;
        reject(Reject::Linear);
        regs[0x70030]^=0x20;
        regs[0x38880c]=0x800000+pixelBytes-64;
        regs[0x388810]=0x40;
        reject(Reject::Mapping);
        regs[0x38880c]+=64;
        assert(range());
        regs[0x38880c]=regs[0x388810]=0;
        for (auto value:{0x3a740000u,~0u}) {
            regs[0x70188]=value;
            reject(Reject::Probe);
        }
        regs[0x70188]=g.stride;
        // Synthetic high bits exercise the field boundaries, not Boot #2 readings.
        for (auto reg:{0x60434,0x60424,0x60438}) {
            unsigned width=reg==0x60434 ? 16 : 20;
            regs[reg]|=1u<<width;
            assert(GOP::fixedRefresh(mmio()));
            regs[reg]|=1u<<(width-1);
            assert(memory.adopt(mmio(),g,entry,[](bool){})==Reject::FixedRefresh &&
                   !Takeover{}.choose(g,memory,mmio()));
            regs[reg]=2047;
        }
        for (auto reg:{0x60420,0x60434,0x60424,0x60438,0x60a70}) {
            auto saved=regs[reg];
            regs[reg]=~0u;
            assert(!GOP::fixedRefresh(mmio()));
            regs[reg]=saved;
        }
        for (auto reg:{0x7019c,0x701ac}) {
            auto result=memory.adopt(mmio(),g,entry,[&](bool pages) {
                if (pages) regs[reg]^=4096;
            });
            assert(result==Reject::Drift);
            regs[reg]^=4096;
        }
        assert(memory.limit(mmio())==64ull<<20);
        regs[0x108040]|=0xa5000000;
        regs[0x1082c0]|=0x5a000000;
        assert(memory.limit(mmio())==64ull<<20);
        regs[0x108040]&=0xffff;
        regs[0x1082c0]&=0xffff;
        unsigned reports=0;
        auto result=memory.adopt(mmio(),g,entry,[&](bool pages) {
            assert(reports==unsigned(pages) && g.surface==0xfea00000 && entry==0x800003);
            ++reports;
        });
        assert(result==Reject::None && reports==2);
        assert(g.stride==0x3a7400b4 && g.strideBlocks()==180);
        assert(g.linear() && g.link()==8 && !g.native() && memory.present(g,entry,mmio()));
        assert(range()==&aperture && aperture.address==0x4000800000ull && aperture.bytes==5400*4096);
        struct Nub {
            bool ready=false, matched=false;
            bool setProperty(const char *key,bool value) {
                return ready=value && !strcmp(key,"XeFramebufferReady");
            }
            void registerService(unsigned flags) { matched=ready && flags==8; }
        } nub;
        assert(DisplayMatch::publish(&nub,8) && nub.matched);
        GOP sibling{};
        regs[0x70188]=180;
        assert(GOP::probe(DisplayRead::from(mmio()),sibling) && sibling.sameScanout(g));
        regs[0x70188]=g.stride;
    }
    using Scenario=void (*)(Board &,Graphics &,XeHardwareOwner &);
    void run(const char *path=nullptr,Scenario scenario=nullptr) {
        boot.diag=&diag;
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
        regs[0x138000]=regs[0x138020]=(24u<<16)|108;
        regs[0x13800c]=48;
        regs.insert({{0x60000,(3249u<<16)|2879},{0x6000c,(2047u<<16)|1919},
            {0x70008,0xc0000000},{0x60400,0x8a100006},{0x60410,0x41},{0x70030,0x01000020},
            {0x70180,0x82100008},{0x7019c,0x100000},{0x701ac,0x100000},
            {0x70190,(1919u<<16)|2879},{0x70188,180},{0x71008,0xc0000000}});
        // GGC: 8 MiB GSM + 64 MiB DSM. Model WOPCM=8 MiB, no PSMI.
        regs[0x108040]=0x2c0;
        regs[0x1082c0]=3<<7;
        if (huawei) {
            // XeTier3 Boot #2, 85539A73. Only these twelve registers were captured.
            regs[0x70008]=0xc0000000;
            regs[0x60000]=0x0cb10b3f;
            regs[0x6000c]=0x07ff077f;
            regs[0x70190]=0x077f0b3f;
            regs[0x7018c]=regs[0x701a4]=0;
            regs[0x70188]=0x3a7400b4;
            regs[0x7019c]=regs[0x701ac]=0xfea00000;
            regs[0x70180]=0x84000008;
            regs[0x60400]=0x8a000006;
            regs[0x70030]=0x01000000;
            // Model MSA, fixed RR and the contiguous stolen mapping below.
            regs[0x60410]=0x21;
            regs[0x60420]=1u<<31;
            regs[0x60424]=regs[0x60434]=regs[0x60438]=2047;
        }
        GOP &g=firmware;
        assert(GOP::probe(DisplayRead::from(mmio()),g) && g.native({1,unsigned(!huawei)}));
        static_assert(pixelBytes==GOP::bytes && pixelBytes/page==5400);
        auto ptes=gsm.data()+g.surface/page;
        for (unsigned i=0;i<pixelBytes/page;++i) ptes[i]=0x800003+i*page;
        GOPMemory mapping{gsm.data(),gfx0::bar2,gfx0::apertureBytes};
        Takeover layout;
        auto shortBar=mapping;
        shortBar.length=0x800000+pixelBytes-1;
        assert(!layout.choose(g,shortBar,mmio()));
        ptes[0]=0;
        assert(!layout.choose(g,mapping,mmio()));
        ptes[0]=0x800003;
        if (huawei) {
            coldBoot(mapping);
            regs[0xc050]=0x7f3001; regs[0xc340]=0x4001;
            regs[0x38c050]=0x6f7001; regs[0x38c340]=0x100003;
            // Cold GSM, with the GOP and an unrelated Present mapping left intact.
            for (unsigned i=0;i<g.surface/page;++i)
                gsm[i]=(1ull<<63)|(uint64_t(i)<<12)|(i&1);
        }
        gsm[0x1800000/page]=0x12345001; // unrelated firmware mapping
        if (huawei) {
            for (unsigned i=0;i<3;++i) gsm[(GsmScan::preferred-i*GsmScan::stride)/page+GsmScan::pages-1]=1;
            assert(!layout.choose(g,mapping,mmio()) && !layout.window.gsm);
            for (unsigned i=1;i<3;++i) gsm[(GsmScan::preferred-i*GsmScan::stride)/page+GsmScan::pages-1]=1ull<<63;
        }
        auto initial=gsm;
        assert(layout.choose(g,mapping,mmio()) && layout.end==uint64_t(g.surface)+pixelBytes);
        w=layout.window;
        assert(w.base==GsmScan::preferred-(huawei?GsmScan::stride:0));
        assert(w.base>0x1800000 && uint64_t(w.base)+w.bytes<=ggttTop);
        assert(huawei ? layout.end==0xfff18000 && w.base+w.bytes<=layout.first : w.base>=layout.end);
        if (huawei) {
            assert(layout.scan.invalidHigh==GsmScan::pages && !layout.scan.validPresent);
            for (unsigned i=0;i<GsmScan::pages;++i) initial[w.base/page+i]=0;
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
            ++b.maps; return b.barFault==2?0:gfx0::apertureBytes;
        },[](void *p){ static_cast<Board *>(p)->maps=0; }};
        if (barFault==3) css[16]++;
        if (barFault==4) w.gsm[42]=1;
        bool ok=provider.XeReserveMTL7D55V1(bars,allocator(),gfx0::primary,6,layout,pixels,
                    path?data.data():reinterpret_cast<uint8_t *>(css),path?unsigned(data.size()):sizeof(css)) &&
                provider.XeAcquireMTL7D55V1(gfx0::revision,image) &&
                boot.addSurface({this,nullptr,0x202000000ull,pixelBytes}) &&
                boot.addSurface({this,nullptr,0x204000000ull,pixelBytes}) &&
                boot.protect(g,mapping,layout.entry) && owner.acquire(allocator(),image);
        if (barFault==4) {
            assert(!diag.ggtt && diag.validPresent==1 && w.gsm[42]==1);
            w.gsm[42]=0;
        }
        if (ok) {
            Graphics gpu(mmio());
            PowerLease domains{};
            bool cycles=!shutdownFault && (fault==none || fault>=mediaWake);
            if (cycles) assert(boot.power(domains) && gpu.attachPower(domains));
            ok=gpu.start(owner.boot,&diag);
            if (ok && !gpu.awaitPrimary()) {
                assert(fault==primaryTimeout && gpu.guc.state()==GuCTransport::idle);
                assert(gpu.stop());
                ok=false;
            }
            if (ok) {
                Routes routes;
                assert(!regs[0x190008] && gpu.compute.state()==GuCTransport::ready &&
                       gpu.guc.state()==GuCTransport::ready);
                if (fault>=mediaWake) {
                    assert(!gpu.activate() && !gpu.ready());
                    routes.disable(mmio());
                    gpu.stop();
                    assert(!boot.quarantined());
                    ok=false;
                } else {
                    if (cycles) assert(gpu.activate() && regs[0xa210]==1 && regs[0x38a210]==2);
                    assert(gpu.ready() && routes.prepare(mmio()) && !routes.enabled() && !regs[0x190008]);
                    // An edge arrived while Family2 was creating its private loop.
                    regs[0x190008]|=1;
                    regs[0x190010]=regs[0x190018]=1;
                    regs[0x190060]=0x80048000;
                    assert(routes.enable(mmio()) && (regs[0x4440c]&1) && (regs[0x4441c]&1));
                    assert(regs[0x190008]==0x80000000 && !regs[0x190010] && !regs[0x190018]);
                    if (scenario) scenario(*this,gpu,owner);
                    else execute(gpu,*owner.space,1);
                    if (cycles && !scenario) for (unsigned i=0;i<30;i++) {
                        assert(gpu.sleep() && !boot.scanout() && !w.gsm[0]);
                        assert(owner.space->renew() && gpu.resume(owner.boot,owner.space->root()));
                        assert(!static_cast<uint32_t *>(boot.stamps().cpu)[16]);
                        assert(gpu.compute.state()==GuCTransport::ready && gpu.guc.receive() && gpu.activate());
                        regs[0x70040]=0;
                        execute(gpu,*owner.space,i+2);
                    }
                    routes.disable(mmio());
                    assert(!regs[0x4440c] && !regs[0x4441c] && !regs[0x190008]);
                    if (shutdownFault) {
                        if (shutdownFault==1) fault=gt;
                        else regs[0x701ac]=w.address(DPT);
                        assert(!gpu.stop() && boot.quarantined() && !boot.scanout());
                        owner.release();
                        assert(live==12 && w.gsm[0] && !boot.release());
                        fault=none;
                        regs[0x701ac]=firmware.surface;
                        assert(boot.retryStop());
                    } else assert(gpu.stop());
                }
            }
        }
        assert(ok==(!fail && !barFault && fault==none));
        owner.release();
        assert(provider.release() && !maps && !live && !regs[0xdfc] && !regs[0xd84]);
        assert(gsm==initial && !regs[0x380dfc]);
        if (fault!=none) {
            assert(regs[0x7019c]==g.surface && regs[0x701ac]==g.live && regs[0x70180]==g.ctl);
            if (fault==wake || fault==mediaWake)
                assert(diag.step==Diagnostic::Force && !diag.fw[fault==mediaWake]);
            else assert(diag.step==Diagnostic::GuC && diag.fw[0]);
            if (fault==ready || fault==dma) assert(diag.gt[0].status==(fault==ready?0u:0xf000u));
            if (fault==mediaDMA) assert(!diag.gt[1].status && diag.gt[0].status==0xf000);
            if (fault==mediaDMA || fault==mediaReply) assert(diag.guc==3 && diag.fw[1]);
        }
        power=false;
    }
    uint64_t execute(Graphics &gpu, AddressSpace &as, unsigned expected) {
        auto &a=*static_cast<AdsBlob *>(allocs[0].cpu);
        assert(a.header.state[0][0].count==10 && a.header.state[3][0].count==5 && a.header.state[4][0].count==5);
        assert(a.header.priv==w.address(ADS)+0x7000 && a.header.policies==w.address(ADS)+4572);
        assert(a.header.golden[0]==a.header.golden[3]+2*page && a.header.golden[4]==a.header.golden[0]+14*page);
        assert(a.header.golden[4]+14*page==w.address(ADS)+allocs[0].length-3*page);
        for (unsigned c:{0u,3u,4u}) {
            auto list=a.header.state[c][0];
            assert(list.address==w.address(ADS)+0x6000+(c==0?0:c==3?160:240));
            auto r=static_cast<uint32_t *>(allocs[0].cpu)+(list.address-w.address(ADS))/4;
            unsigned base=c==0 ? 0x2000:c==3 ? 0x22000:0x1a000;
            unsigned offsets[]={0xc4,0x98,0x29c,0x80,0xa8};
            for (unsigned k=0;k<5;++k,r+=4)
                assert(r[0]==base+offsets[k] && !r[1] && r[2]==(k==0 || k==2) && !r[3]);
            if (!c) assert(r[0]==0x14800 && r[2]==1 && r[4]==0xe49c && r[8]==0xe5f0 && r[12]==0xe4f4 && r[16]==0xe18c);
            assert(a.header.engineSize[c]==(c==3 ? 1:13)*page-384);
            assert(!static_cast<AdsBlob *>(allocs[9].cpu)->header.state[c][0].count);
        }
        assert(a.header.wa[2]==8 && !a.header.wa[1]);
        auto wa=static_cast<uint32_t *>(allocs[0].cpu)+(a.header.wa[0]-w.address(ADS))/4;
        assert(wa[0]==0x90020000 && wa[1]==0x900b0000);
        assert(a.policy.valid && a.info.map[4][0]==0 && a.info.map[4][1]==32 && a.info.masks[0]==1);
        for (unsigned i=1;i<=2;++i) {
            auto regs=static_cast<uint32_t *>(allocs[i].cpu)+(ringBytes+page)/4;
            assert(regs[2]==(i==1?0x2244:0x1a244) && regs[0x31]==0x1234 &&
                   regs[0x33]==0xc00001b && regs[11]==0x3001);
        }
        auto dpt=static_cast<uint64_t *>(allocs[3].cpu);
        assert(dpt[0]==0x20000200000001ull && !dpt[90] && dpt[128]==dpt[0]+90*page);
        assert(dpt[59*128+89]==dpt[0]+pixelBytes-page && !dpt[7679]);
        assert(w.gsm[offset[DPT]/page]==pte(allocs[3].pa,3));
        assert(boot.linearScanout()==w.address(Linear));
        for (unsigned i=0;i<pixelBytes/page;++i)
            assert(w.gsm[offset[Linear]/page+i]==pte(0x200000000ull+i*page,2));
        assert(as.open(5) && as.open(6) && as.open(8));
        Resource res;
        // The display DPT has 38 padding entries per row. Import the
        // same 5400 physical tiles into the contiguous client VA.
        constexpr uint64_t va=0x2000000, mask=((1ull<<46)-page);
        assert(res.prepare(as,this,va,pixelBytes,{dpt,[](void *,unsigned n){return n==pixelBytes;},
            [](void *p,unsigned off)->uint64_t {
                unsigned tile=off/page;
                return static_cast<uint64_t *>(p)[tile/90*128+tile%90]&mask;
            },[](void *){}}));
        for (unsigned off=0;off<pixelBytes;off+=page)
            assert(as.entry(va+off)==((0x200000000ull+off)|0x1b));
        XeKernelCommand cmd{};
        cmd.bytes=sizeof(cmd);
        cmd.opcode=2;
        auto stage=[](void *p,uint64_t root,uint64_t token){
            return static_cast<GuCBoot *>(p)->stage(root,token);
        };
        XeSubmitArgs args{0,1,{11,12,{}}};
        XeSegmentBlock segments{};
        segments.count=segments.list.resources=segments.list.groups=segments.list.used=1;
        segments.list.ids[0]=res.handle(this);
        segments.list.end=sizeof(cmd);
        XeSegment snapshot{};
        assert(!xeSnapshotSubmit(&args,sizeof(args),12,11,&cmd,sizeof(cmd),&segments,sizeof(segments),&snapshot));
        assert(xeSnapshotSubmit(&args,sizeof(args),11,12,&cmd,sizeof(cmd),&segments,sizeof(segments),&snapshot));
        assert(xeParseSegment(&snapshot,sizeof(snapshot))==res.handle(this));
        assert(res.submit(gpu,this,&snapshot.command,&snapshot.command+1,&boot,stage));
        auto token=static_cast<uint32_t *>(boot.stamps().cpu)[16];
        assert(token==expected);
        struct Frame {
            Board *board;
            uint64_t done=0, retired=0, ns=PanelMode::frameNs;
            VBlank vbl{};
            Transaction tx;
            explicit Frame(Board *b):board(b),tx(b->mmio(),this,[](void *p,uint64_t n) {
                static_cast<Frame *>(p)->done=n;
            },b->firmware.link()) {}
        } frame(this);
        DisplayEdges edges;
        Events events{&frame,[](void *p)->uint64_t{
            return static_cast<uint32_t *>(static_cast<Frame *>(p)->board->boot.stamps().cpu)[16];
        },[](void *p,uint64_t n){static_cast<Frame *>(p)->retired=n;},
        &edges,&frame,[](void *p,uint64_t n){
            auto &f=*static_cast<Frame *>(p);
            assert(f.tx.produced(n,f.ns+100));
        },[](void *p){return static_cast<Frame *>(p)->board->boot.mediaIRQ();}};
        auto vblank=[&] {
            ++regs[0x70040];
            regs[0x190008]|=1; regs[0x190010]=0x10000;
            regs[0x44200]=0x80230000; regs[0x44408]=regs[0x44418]=regs[0x44478]=1;
            assert(interrupt(mmio(),gpu,as,events));
            frame.vbl.handle(edges,frame.tx,frame.ns);
            assert(!regs[0x44408] && !regs[0x44418] && !regs[0x44478]);
        };
        vblank();
        assert(frame.vbl.count()==1 && frame.vbl.externalCount()==1 && frame.vbl.connections()==1);
        assert(frame.tx.submitTransaction(token,boot.scanout(),500,true));
        if (!shutdownFault) {
            regs[0x190008]|=1; regs[0x190010]=2; regs[0x19001c]=1; regs[0x190064]=0x81048000;
            assert(interrupt(mmio(),gpu,as,events) && !regs[0x19001c] && !frame.retired);
        }
        regs[0x190008]|=1; regs[0x190010]=regs[0x190018]=1; regs[0x190060]=0x80000001;
        assert(interrupt(mmio(),gpu,as,events) && frame.retired==token && res.complete(this));
        assert(res.close(as,gpu));
        assert(regs[0x70188]==90 && regs[0x7019c]==w.address(DPT) && !frame.done);
        assert(regs[0x70180]==(firmware.ctl|(5u<<10)));
        regs[0x701ac]=regs[0x7019c];
        frame.ns*=2;
        vblank();
        assert(frame.done==token && !frame.tx.stats().missed && !frame.tx.stats().skipped && boot.handBack() && regs[0x70188]==180 &&
               regs[0x701ac]==firmware.surface && regs[0x70180]==firmware.ctl);
        if (huawei) {
            assert(frame.tx.submitDisplay(boot.linearScanout()));
            assert(regs[0x70188]==180 && regs[0x7019c]==w.address(Linear));
            regs[0x701ac]=regs[0x7019c];
            frame.ns+=PanelMode::frameNs;
            vblank();
            assert(frame.tx.linearRetired==1 && frame.tx.linear() && frame.tx.idle());
            assert(boot.handBack() && regs[0x701ac]==firmware.surface && regs[0x70180]==firmware.ctl);
        }
        return frame.done;
    }
};
