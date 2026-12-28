// SPDX-License-Identifier: MIT
#include "../XeMTLDriver/Surface.h"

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
        irq.clients=[](void *p){ ++*static_cast<unsigned *>(p); };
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
        [](void *p){ assert(static_cast<SharedTile *>(p)->refs--); }};
    }
};

static void handoff(Board &b,Graphics &gpu,XeHardwareOwner &owner) {
    auto &ws=*owner.clientSpace(0), &app=*owner.clientSpace(1), &bad=*owner.clientSpace(2);
    ws.display=true;
    Continuous d(b,gpu,ws);
    SharedTile tiles[3]{};
    assert(app.open(5) && app.open(6) && bad.open(5) && bad.open(6));
    for (unsigned i=0;i<3;++i) {
        auto &t=tiles[i];
        t.pa=0x200000000ull+i*0x2000000;
        assert(ws.remove(d.block.group[0].ids[i]));
        assert(app.root()!=ws.root() && t.writer.prepare(app,&t,0x10000000+i*0x2000000,pixelBytes,t.pages()) &&
            t.reader.prepare(ws,&t,(i+1)*0x2000000,pixelBytes,t.pages()));
    }
    Resident hang{0,&bad};
    assert(bad.bind(0x400000,0x800000,65536,hang.id));
    XeInlineBatch compute{XeInlineMI,36,XeMICompute,0,{XeMIStore,0x400000,0,7,XeMIEnd}};
    b.stalledID=Contexts::first+1;
    assert(bad.dispatchBatch(gpu,&hang,1,&compute,compute.bytes,nullptr,stageBatch));
    auto ring=[&](unsigned lane,unsigned back) {
        auto base=static_cast<uint32_t *>(b.allocs[11].cpu)+page+lane*Contexts::stride/4;
        return base+((gpu.clients->slots[lane].tail+ringBytes-back)%ringBytes)/4;
    };
    b.deferWrites=true;
    for (unsigned n=1;n<=1200;++n) {
        if (n==300) assert(bad.timeout(gpu,bad.inFlight()) && gpu.ready());
        if (n==601) {
            assert(gpu.sleep() && gpu.resume(owner.boot,owner.space->root()) && gpu.guc.receive() && gpu.activate());
            d.vbl.rebase();
        }
        unsigned i=(n-1)%3;
        auto &t=tiles[i];
        uint32_t va=0x10000000+i*0x2000000;
        Resident producer{t.writer.handle(&t),&t};
        Resident consumer[]={{t.reader.handle(&t),&t},{d.block.group[0].ids[3],&d}};
        XeInlineBatch write{XeInlineMI,36,XeMIRender,0,{XeMIStore,va,0,n,XeMIEnd}};
        XeInlineBatch read{XeInlineMI,40,XeMIRender,0,{XeMIMove,0x400000,0,(i+1)*0x2000000,0,XeMIEnd}};
        assert(app.dispatchBatch(gpu,&producer,1,&write,write.bytes,nullptr,stageBatch));
        write.words[3]=~0u;
        assert(ws.dispatchBatch(gpu,consumer,2,&read,read.bytes,nullptr,stageBatch));
        auto fence=ws.inFlight();
        assert(gpu.clients->slots[ws.lane].waitingOn==unsigned(app.lane));
        auto target=b.boot.scanout(i);
        assert(target && d.pipe.submitTransaction(fence,target,500,true));
        if (n>1197) assert(t.writer.complete(&t) && t.reader.complete(&t));
        assert(t.refs==2 && !ws.complete(gpu,fence));
        auto store=ring(app.lane,64), wait=ring(ws.lane,96);
        auto dpt=static_cast<uint64_t *>(b.allocs[3].cpu)+i*8192;
        assert(store[0]==XeMIStore && store[1]==va && store[3]==n &&
            app.entry(va)==ws.entry((i+1)*0x2000000) && (dpt[0]&((1ull<<46)-page))==t.pa);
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
        assert(t.refs==(n>1197 ? 1u:2u));
        // Virtual GPU consumes the semaphore and executes the following stamp.
        auto move=wait+5;
        assert(move[0]==XeMIMove && move[1]==0x400000 && ws.entry(move[3])==ws.entry((i+1)*0x2000000));
        auto stamp=ring(ws.lane,32);
        d.words[(stamp[2]-b.w.address(StampPage))/4]=stamp[4];
        auto &r=b.regs;
        r[0x190008]|=1; r[0x190010]=r[0x190018]=1; r[0x190060]=0x80000001;
        assert(interrupt(b.mmio(),gpu,ws,d.events) && d.retired==fence && r[0x7019c]==target);
        assert(gpu.clients->available(unsigned(app.lane)));
        t.reader.reap();
        assert(t.refs==(n>1197 ? 0u:2u));
        r[0x701ac]=target;
        d.blank();
        assert(d.done==fence && d.pipe.scanout()==target);
    }
    auto stats=d.pipe.stats();
    assert(stats.latched==1200 && !stats.missed && !stats.lateFence && !stats.skipped && !stats.phaseErrorNs);
    assert(b.boot.handBack() && bad.close(gpu) && app.close(gpu) && ws.close(gpu));
    puts("1200/1200 simulated Tile4 handoffs, 120 Hz, 0 missed/late/skipped, CCS hang isolated, sleep/resume, 0 pins");
}
