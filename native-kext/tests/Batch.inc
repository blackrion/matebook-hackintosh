// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/SurfaceExchange.hpp"

static void layouts() {
    for (unsigned f:{XeBGRA8,XeRGB10A2,XeNV12,XeP010}) {
        unsigned planes=f>=XeNV12 ? 2:1;
        unsigned bpp=planes==1 ? 4:f==XeNV12 ? 1:2;
        XeSurfaceLayout s{f,planes,1,256,256,256*384*bpp,
            {{256,256,bpp,256*bpp,0},{128,128,2*bpp,256*bpp,65536*bpp}}};
        assert(xeValidSurface(&s));
        auto &p=s.plane[planes-1];
        p.pitch+=64; assert(!xeValidSurface(&s)); p.pitch-=64;
        p.width++; assert(!xeValidSurface(&s)); p.width--;
        p.offset++; assert(!xeValidSurface(&s)); p.offset--;
        if (planes==2) {
            p.offset-=4096; assert(!xeValidSurface(&s)); p.offset+=4096;
        }
        s.bytes=p.offset+p.pitch*p.height-4096;
        assert(!xeValidSurface(&s));
    }
}

static uint64_t stageBatch(void *,uint64_t root,uint64_t token) { return root && token; }
using Resident=AddressSpace::Resident;
static void batches(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    auto &as=*owner.clientSpace(1);
    assert(as.open(5) && as.open(6));
    Resident r[32]{};
    for (unsigned i=0;i<32;++i) {
        r[i].descriptor=r+i;
        assert(as.bind(0x400000+i*65536,0x800000+i*65536,65536,r[i].id));
    }
    XeInlineBatch cmd{XeInlineMI,40,XeMICopy,0,{XeMIMove,0x400000,0,0x5ffffc,0,XeMIEnd}};
    auto submit=[&](unsigned n=32) { return as.dispatchBatch(gpu,r,n,&cmd,cmd.bytes,nullptr,stageBatch); };
    auto saved=cmd;
    assert(!submit(33) && !submit(31));
    for (unsigned i:{0u,1u,2u,3u,4u,5u}) {
        cmd=saved;
        cmd.words[i]=i==0 ? 0x11000001:~0u;
        assert(!submit());
    }
    cmd=saved; cmd.words[1]=0x600000; assert(!submit());
    cmd=saved; cmd.words[0]|=1<<22; assert(!submit());
    cmd=saved; cmd.bytes=39; assert(!submit());
    cmd.bytes=sizeof(cmd)+4; assert(!submit());
    cmd=saved; cmd.engine=3; assert(!submit());
    assert(!as.inFlight() && as.lane<0 && b.registrations.empty());
    cmd=saved;
    for (unsigned engine:{XeMICopy,XeMICompute,XeMIRender}) {
        cmd.engine=engine;
        assert(submit() && as.inFlight() && !as.remove(r[31].id));
        auto &slot=gpu.clients->slots[as.lane];
        assert(slot.kind==(engine==XeMICopy ? Contexts::Copy:engine==XeMICompute ? Contexts::Compute:Contexts::Render));
        unsigned events=0;
        Events irq{};
        irq.receiver=&events;
        irq.clients=[](void *p,unsigned){ ++*static_cast<unsigned *>(p); };
        b.regs[0x190008]|=1; b.regs[0x190010]=b.regs[0x190018]=1;
        b.regs[0x190060]=0x80000001 | ((engine==XeMICopy ? 3:engine==XeMICompute ? 5:0)<<16);
        assert(interrupt(b.mmio(),gpu,as,irq) && events==1 && as.complete(gpu,as.inFlight()));
    }
    assert(as.close(gpu) && as.tables()==1);
    puts("RCS0 CCS0 BCS0: 32 bindings, 13 malformed/foreign accesses rejected before registration");
}

struct SharedTile {
    uint64_t pa;
    unsigned refs=0, pixel=0;
    Resource writer,reader;
    Pages pages() {
        return {this,[](void *p,unsigned n) {
            if (n!=pixelBytes) return false;
            ++static_cast<SharedTile *>(p)->refs;
            return true;
        },[](void *p,unsigned off){ return static_cast<SharedTile *>(p)->pa+off; },
        [](void *p){ auto &n=static_cast<SharedTile *>(p)->refs; assert(n); --n; }};
    }
};

static void handoff(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    auto &ws=*owner.clientSpace(0), &app=*owner.clientSpace(1), &bad=*owner.clientSpace(2);
    ws.display=true;
    Continuous d(b,gpu,ws);
    SharedTile tiles[200]{};
    assert(app.open(5) && app.open(6) && bad.open(5) && bad.open(6));
    for (unsigned i=0;i<3;++i) assert(ws.remove(d.block.group[0].ids[i]));
    auto pool=b.boot.leaseSurfaces();
    assert(pool && !b.boot.scanout());
    SurfaceExchange exchange(*pool,gpu);
    XeSurfaceLayout layout{XeRGB10A2,1,1,2880,1920,pixelBytes,{{2880,1920,4,11520,0}}};
    for (unsigned i=0;i<200;++i) tiles[i].pa=0x300000000ull+uint64_t(i)*0x2000000;
    Resident hang{0,&bad};
    assert(bad.bind(0x400000,0x800000,65536,hang.id));
    XeInlineBatch compute{XeInlineMI,36,XeMICompute,0,{XeMIStore,0x400000,0,7,XeMIEnd}};
    b.stalledID=Contexts::first+1;
    assert(bad.dispatchBatch(gpu,&hang,1,&compute,compute.bytes,nullptr,stageBatch));
    auto ring=[&](unsigned lane,unsigned back) {
        auto base=static_cast<uint32_t *>(b.allocs[11].cpu)+page/2+lane*Contexts::stride/4;
        return base+((gpu.clients->slots[lane].tail+ringBytes-back)%ringBytes)/4;
    };
    b.deferWrites=true;
    for (unsigned n=1;n<=1200;++n) {
        if (n==300) assert(bad.timeout(gpu,bad.inFlight()) && gpu.ready());
        if (n==601) {
            assert(gpu.sleep() && gpu.resume(owner.boot,owner.space->root()) && gpu.guc.receive() && gpu.activate());
            d.vbl.rebase();
        }
        unsigned i=(n-1)%200;
        auto &t=tiles[i];
        uint32_t va=0x10000000;
        assert(!t.refs && app.root()!=ws.root() && t.writer.prepare(app,&t,va,pixelBytes,t.pages()));
        Resident producer{t.writer.handle(&t),&t};

        XeInlineBatch write{XeInlineMI,36,XeMIRender,0,{XeMIStore,va,0,n,XeMIEnd}};
        XeInlineBatch read{XeInlineMI,40,XeMIRender,0,{XeMIMove,0x400000,0,0x2000000,0,XeMIEnd}};
        assert(app.dispatchBatch(gpu,&producer,1,&write,write.bytes,nullptr,stageBatch));
        DptPool::Key key{i+1,app.inFlight()};
        auto target=exchange.publish(app,key,layout,t.pages());
        assert(target && !exchange.publish(app,key,layout,t.pages()));
        assert(!exchange.import(ws,key,&bad,0x2000000,t.reader));
        assert(!exchange.import(ws,{key.id,key.fence+1},&t,0x2000000,t.reader));
        assert(exchange.import(ws,key,&t,0x2000000,t.reader));
        Resident consumer[]={{t.reader.handle(&t),&t},{d.block.group[0].ids[3],&d}};
        write.words[3]=~0u;
        assert(ws.dispatchBatch(gpu,consumer,2,&read,read.bytes,nullptr,stageBatch));
        auto fence=ws.inFlight();
        assert(gpu.clients->slots[ws.lane].waitingOn==unsigned(app.lane));
        assert(!exchange.flip(ws,{key.id,key.fence+1},d.pipe,500));
        assert(exchange.flip(ws,key,d.pipe,500));
        assert(!pool->retire(fence+1,target) && !pool->retire(fence,target+65536));
        assert(t.writer.complete(&t) && t.reader.complete(&t));
        assert(pool->release(key) && pool->release(key) && !pool->release(key));
        assert(t.refs==3 && !ws.complete(gpu,fence));
        auto store=ring(app.lane,64), wait=ring(ws.lane,96);
        auto dpt=static_cast<uint64_t *>(b.allocs[3].cpu)+(target-b.w.address(DPT))/8;
        assert(store[0]==XeMIStore && store[1]==va && store[3]==n &&
            app.entry(va)==ws.entry(0x2000000) && (dpt[0]&((1ull<<46)-page))==t.pa);
        assert(wait[0]==0x0e40c003 && wait[1]==app.inFlight() &&
            wait[2]==b.w.address(StampPage)+Contexts::stamp(app.lane) && !wait[3] && !wait[4]);
        auto &observed=d.words[(wait[2]-b.w.address(StampPage))/4];
        assert(observed!=wait[1] && !app.complete(gpu,app.inFlight()));
        auto signal=ring(app.lane,32);
        t.pixel=store[3];
        d.words[(signal[2]-b.w.address(StampPage))/4]=signal[4];
        assert(observed==wait[1] && t.pixel==n);
        assert(app.complete(gpu,app.inFlight()));
        assert(!gpu.clients->available(unsigned(app.lane)));
        t.writer.reap();
        assert(t.refs==2);
        // Virtual GPU consumes the semaphore and executes the following stamp.
        auto move=wait+5;
        assert(move[0]==XeMIMove && move[1]==0x400000 && ws.entry(move[3])==ws.entry(0x2000000));
        auto stamp=ring(ws.lane,32);
        d.words[(stamp[2]-b.w.address(StampPage))/4]=stamp[4];
        auto &r=b.regs;
        r[0x190008]|=1; r[0x190010]=r[0x190018]=1; r[0x190060]=0x80000001;
        assert(interrupt(b.mmio(),gpu,ws,d.events) && d.retired==fence && r[0x7019c]==target);
        assert(gpu.clients->available(unsigned(app.lane)));
        t.reader.reap();
        assert(t.refs==1);
        r[0x701ac]=target;
        d.blank();
        assert(d.done==fence && d.pipe.scanout()==target && t.refs==1 && pool->count()==1);
        assert(!tiles[(i+199)%200].refs);
    }
    auto stats=d.pipe.stats();
    assert(stats.latched==1200 && !stats.missed && !stats.lateFence && !stats.skipped && !stats.phaseErrorNs);
    assert(b.boot.handBack() && bad.close(gpu) && app.close(gpu) && ws.close(gpu));
    assert(!pool->count());
    for (auto &t:tiles) assert(!t.refs && t.pixel);
    for (unsigned i=0;i<3*8192;++i) assert(!static_cast<uint64_t *>(b.allocs[3].cpu)[i]);
    puts("200 surfaces / 3 DPT slots: 1200/1200 simulated Tile4 handoffs, 120 Hz, 0 missed/late/skipped, CCS hang isolated, sleep/resume, 0 pins");
}

static void encoded(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    unsigned rejected=0;
    Resident resources[3][5]{};
    std::vector<uint8_t> images[3];
    uint64_t sync[3]{},programs[3]{};
    auto phys=[](void *p,unsigned off) { return *static_cast<uint64_t *>(p)+off; };
    auto &foreign=*owner.clientSpace(4);
    uint32_t id=0;
    assert(foreign.open(5) && foreign.open(6) && foreign.bind(0x4000000,0x7000000,0x40000,id));
    b.deferWrites=true;
    for (unsigned engine:{XeMIRender,XeMICompute,XeMICopy}) {
        auto &as=*owner.clientSpace(engine+1);
        assert(as.open(5) && as.open(6));
        auto r=resources[engine];
        unsigned base=0x1000000*(engine+1);
        for (unsigned i=0;i<3;++i) {
            r[i].descriptor=r+i;
            assert(as.bind(0x1100000+i*0x1000000,base+i*0x40000,0x40000,r[i].id));
        }
        sync[engine]=base+0x100000;
        programs[engine]=base+0x200000;
        r[3].descriptor=sync+engine;
        assert(as.importPages(0xfe4000,page,sync+engine,phys,r[3].id));
        const char *paths[]={"build/triangle.dw","build/vector.dw","build/copy.dw"};
        std::ifstream input(paths[engine],std::ios::binary);
        XeInlineBatch cmd{XeInlineMI,0,engine,0,{}};
        input.read(reinterpret_cast<char *>(cmd.words),sizeof(cmd.words));
        assert(input.eof() && input.gcount()>4 && input.gcount()%4==0);
        unsigned n=unsigned(input.gcount())/4;
        cmd.bytes=16+4*n;
        auto &image=images[engine];
        unsigned bindings=engine==XeMICopy ? 4:5;
        if (engine!=XeMICopy) {
            bool render=engine==XeMIRender;
            std::ifstream state(render ? "build/triangle.state":"build/vector.state",std::ios::binary);
            image.resize(render ? 3*page:page);
            assert(state.read(reinterpret_cast<char *>(image.data()),image.size()));
            if (render) {
                uint64_t target=0;
                memcpy(&target,image.data()+2*page+128+32,sizeof(target));
                assert(target==0x1100000);
            }
            r[4].descriptor=image.data();
            assert(as.importProgram(render ? profile::Triangle:profile::VecAdd,
                                    programs+engine,phys,r[4].id));
            assert((as.entry(0xfe1000)&3)==1);
        }
        auto submit=[&](unsigned count) {
            return as.dispatchBatch(gpu,r,count,&cmd,cmd.bytes,nullptr,stageBatch);
        };
        auto prior=as.lane;
        auto registrations=b.registrations.size();
        auto deny=[&](unsigned count=0) {
            assert(!submit(count ? count:bindings) && !as.inFlight() && as.lane==prior && b.registrations.size()==registrations);
            ++rejected;
        };
        auto good=cmd;
        for (unsigned i=0;i<n;++i) {
            cmd.words[i]^=1;
            deny();
            cmd=good;
        }
        for (unsigned i=2;i<n;++i) {
            cmd.bytes=16+4*i;
            cmd.words[i-1]=XeMIEnd;
            deny();
            cmd=good;
        }
        cmd.words[0]=0x11000001; deny();
        cmd=good; cmd.engine=engine==XeMICopy ? XeMIRender:XeMICopy; deny();
        if (engine==XeMIRender) { cmd.engine=XeMICompute; deny(); }
        cmd=good; deny(3);
        if (engine!=XeMICopy) {
            deny(4);
            cmd={XeInlineMI,36,XeMIRender,0,{XeMIStore,0xfe1000,0,7,XeMIEnd}};
            deny();
            cmd=good;
        }
        if (engine!=XeMIRender) {
            unsigned index=engine==XeMICopy ? 9:60;
            cmd.words[index]=0x4000000; deny();
            cmd.words[index]=0x113f000; deny();
            cmd=good;
        }
        assert(submit(bindings));
        auto &slot=gpu.clients->slots[as.lane];
        auto ring=static_cast<uint32_t *>(b.allocs[11].cpu)+page/2+as.lane*Contexts::stride/4;
        unsigned size=((n-1+7)&~7u)*4;
        auto start=(slot.tail+ringBytes-size-32)%ringBytes;
        assert(!memcmp(ring+start/4,good.words,(n-1)*4));
        assert(!as.complete(gpu,as.inFlight()));
    }
    assert(b.registrations.size()==3);
    for (unsigned engine:{XeMICopy,XeMICompute,XeMIRender}) {
        auto &as=*owner.clientSpace(engine+1);
        auto fence=as.inFlight();
        static_cast<uint32_t *>(b.boot.stamps().cpu)[Contexts::stamp(as.lane)/4]=uint32_t(fence);
        assert(as.complete(gpu,fence));
        if (engine!=XeMICopy) assert(as.remove(resources[engine][4].id) && !as.entry(0xfe1000));
        assert(as.close(gpu) && as.tables()==1);
    }
    assert(foreign.close(gpu) && foreign.tables()==1);
    printf("XeMTLDriver -> GuC 3/3, %u/%u invalid packets rejected before publication\n",rejected,rejected);
}

static void reflectedBatches(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    unsigned denied=0,passed[3]{};
    auto phys=[](void *p,unsigned off) { return *static_cast<uint64_t *>(p)+off; };
    b.deferWrites=true;
    for (unsigned i=0;i<14;++i) {
        bool blt=i>=11,cs=i==1 || i==2 || i==7;
        unsigned engine=blt ? XeMICopy:cs ? XeMICompute:XeMIRender;
        auto &as=*owner.clientSpace(1+i%3);
        assert(as.renew() && as.open(5) && as.open(6));
        const char *copies[]={"linear","tiled","plain"};
        char path[64];
        if (blt) snprintf(path,sizeof(path),"build/%s.dw",copies[i-11]);
        else snprintf(path,sizeof(path),"build/reflected%u.bin",i);
        std::ifstream input(path,std::ios::binary);
        XeInlineBatch cmd{XeInlineMI,0,engine,0,{}};
        input.read(reinterpret_cast<char *>(cmd.words),sizeof(cmd.words));
        unsigned n=0;
        while (n<XeMaxWords && cmd.words[n]!=XeMIEnd) ++n;
        assert(n<XeMaxWords && unsigned(input.gcount())>=4*(n+1));
        cmd.bytes=20+n*4;
        std::vector<uint8_t> arena;
        if (!blt) {
            arena.resize(0x1e0000);
            input.seekg(0);
            assert(input.read(reinterpret_cast<char *>(arena.data()),0xe0000));
            assert(!memcmp(cmd.words,arena.data(),4*(n+1)));
        }
        Resident r[5]{};
        uint64_t pa[]={0x10000000,0x11000000,0x12000000,0x13000000,0x14000000};
        for (unsigned j=0;j<5;j++) r[j].descriptor=pa+j;
        assert(as.importPages(0xfe4000,page,pa+1,phys,r[1].id));
        if (blt) {
            assert(as.bind(0x2100000,pa[0],262144,r[0].id));
            assert(as.bind(0x1100000,pa[2],262144,r[2].id));
        } else {
            r[0].descriptor=arena.data()+0x6000;
            r[1].descriptor=arena.data()+0x4000;
            r[2].descriptor=arena.data()+0x3000;
            r[3].descriptor=arena.data()+0x5000;
            r[4].descriptor=arena.data()+0x1000;
            assert(as.importPages(profile::heap,0x1da000,pa,phys,r[0].id));
            assert(as.importState(0xfe3000,pa+2,phys,r[2].id));
            assert(as.importState(0xfe5000,pa+3,phys,r[3].id));
        }
        auto submit=[&] { return as.dispatchBatch(gpu,r,blt ? 3:5,&cmd,cmd.bytes,nullptr,stageBatch); };
        auto registrations=b.registrations.size();
        auto deny=[&] {
            assert(!submit() && !as.inFlight() && as.lane<0 && b.registrations.size()==registrations);
            ++denied;
        };
        if (!blt) {
            assert(as.importPages(profile::code,8192,pa+4,phys,r[4].id));
            deny();
            assert(as.remove(r[4].id));
            auto kind=cs ? profile::ComputeISA:profile::RenderISA;
            deny(); // stale handle, no ISA mapping
            assert(!as.importProgram(kind,pa,phys,r[4].id) && !r[4].id && !as.entry(profile::code));
            assert(as.importProgram(kind,pa+4,phys,r[4].id));
            uint32_t alias=0;
            assert(!as.bind(0x2000000,pa[4],65536,alias) && !alias);
            uint64_t second=pa[4]+page;
            assert(!as.importPages(0x2000000,page,&second,phys,alias) && !alias);
            assert(!as.entry(0x2000000));
            for (unsigned j:{1u,2u,3u,5u}) assert((as.entry(0xfe0000+j*page)&3)==1);
        }
        auto good=cmd;
        if (cs) {
            cmd.engine=XeMIRender;
            // A truncated walker must also fail on RCS.
            cmd.bytes-=4;
            deny();
            cmd=good;
        }
        cmd.engine=blt ? XeMIRender:cs ? XeMICopy:XeMICompute;
        deny();
        cmd=good;
        for (unsigned j=0;j<n;) {
            auto h=cmd.words[j];
            cmd.words[j]=0x11000001;
            deny();
            cmd=good;
            cmd.words[j]^=1;
            deny();
            cmd=good;
            if (h==0x7b000005) {
                cmd.words[j+2]=65537;
                deny();
                cmd=good;
            }
            if ((h>>16)==0x7808) {
                cmd.words[j+4]=1;
                deny();
                cmd=good;
            }
            if (h==0x72080025) {
                cmd.words[j+7]=0;
                deny();
                cmd=good;
            }
            unsigned offset=0;
            switch (h>>16) {
                case 0x6101: offset=10; break;
                case 0x7810: case 0x7811: case 0x7820: offset=1; break;
                case 0x7208: offset=18; break;
                case 0x7808: case 0x780a: offset=2; break;
                case 0x5050: offset=4; break;
            }
            if (offset) for (unsigned bad:{0x3000u,0x5000u,0xffffffc0u}) {
                cmd.words[j+offset]=bad;
                deny();
                cmd=good;
            }
            j+=h>>16==0x6904 ? 1:2+(h&255);
        }
        assert(submit());
        auto &slot=gpu.clients->slots[as.lane];
        auto ring=static_cast<uint32_t *>(b.allocs[11].cpu)+page/2+as.lane*Contexts::stride/4;
        unsigned start=(slot.tail+ringBytes-((n+7)&~7u)*4-32)%ringBytes;
        assert(!memcmp(ring+start/4,good.words,n*4));
        auto fence=as.inFlight();
        static_cast<uint32_t *>(b.boot.stamps().cpu)[Contexts::stamp(as.lane)/4]=uint32_t(fence);
        assert(as.complete(gpu,fence) && as.close(gpu) && as.tables()==1);
        ++passed[engine];
    }
    printf("Reflected GuC RCS=%u CCS=%u BCS=%u rejected=%u\n",passed[0],passed[1],passed[2],denied);
}
