// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/core/FbCounters.hpp"
#include "Memory.hpp"
#include "../XeGraphics/core/Resource.hpp"
#include "../XeGraphics/core/Pipe.hpp"
#include "../XeGraphics/hw/Interrupt.hpp"
#include "../XeFramebuffer/hw/VBlank.hpp"
#include "../XeMTLDriver/Segment.h"
#include <cstdio>
using namespace xe;
alignas(4096) static CTMemory ct;
static Sim sim;
static unsigned requests, bells, stopped;
static XeMMIO mmio() {
    auto io = sim.io();
    io.store = [](void *ctx, uint32_t r, uint32_t v) {
        Sim::write(ctx,r,v);
        if (r != 0x1901f0) return;
        assert(!v);
        auto &regs = sim.regs;
        auto &flag = regs[0x190240];
        if (flag == 0x508) {
            static const uint32_t cfg[][2] = {{0x09030002,0xa00000},{0x09020002,0xa01000},
                {0x09040001,4096},{0x09060002,0xa00800},{0x09050002,0xa02000},{0x09070001,131072}};
            assert(requests < 6 && regs[0x190244] == cfg[requests][0] &&
                   regs[0x190248] == cfg[requests][1] && !regs[0x19024c]);
            ++requests;
            flag = 0xf0000001;
        } else if (flag == 0x4509) {
            assert(requests == 6 && regs[0x190244] == 1);
            requests = 0;
            flag = 0xf0000000;
        } else ++bells;
    };
    return io;
}
static void rings() {
    GuCPhysCT ring;
    assert(!ring.enable(sim.io(), &ct, 0xa00000)); // no firmware reply
    assert(!ring.enable(mmio(), &ct, 0xfffff000));
    assert(ring.enable(mmio(), &ct, 0xa00000));
    uint32_t msg[255]{1,2,3};
    for (unsigned i = 0; i < 3; ++i) assert(ring.put(msg,255,7) == CTB::ok);
    assert(ring.put(msg,253,8) == CTB::ok && ct.tx.tail == 1022);
    assert(ring.put(msg,3,9) == CTB::full && bells == 4 && ct.tx.tail == 1022);
    ct.tx.head = 256;
    ct.h2g[1022] = ct.h2g[1023] = ~0u;
    assert(ring.put(msg,3,9) == CTB::ok && !ct.h2g[1022] && !ct.h2g[1023] &&
           ct.h2g[0] == 0x90003 && ct.h2g[3] == 3 && ct.tx.tail == 4 && bells == 5);
    ct.tx.status = 1;
    assert(ring.put(msg,1,4) == CTB::broken && bells == 5);
    unsigned n;
    uint16_t f;
    for (unsigned i = 0; i < 128; ++i) {
        auto len = i == 127 ? 254 : 255;
        ct.g2h[ct.rx.tail] = len;
        ct.rx.tail += len+1;
        assert(ring.get(msg,255,n,f) == CTB::ok && n == unsigned(len));
    }
    assert(ct.rx.head == 32767);
    ct.g2h[32767] = 0x70003;
    ct.g2h[0] = 0x90001002;
    ct.rx.tail = 3;
    assert(ring.get(msg,3,n,f) == CTB::ok && f == 7 && msg[0] == 0x90001002 && ct.rx.head == 3);
    ct.rx.tail = 5;
    ct.g2h[3] = 2;
    assert(ring.get(msg,3,n,f) == CTB::broken && ct.rx.head == 3);
    ct.rx.tail = 32768;
    assert(ring.get(msg,3,n,f) == CTB::broken);
    ring.invalidate();
    GuCTransport transport;
    transport.attach(ring);
    for (int pass = 0; pass < 2; ++pass) {
        assert(ring.enable(mmio(), &ct, 0xa00000));
        assert(transport.registerLRC(1,0x900000,0) && transport.enable(50));
        if (!pass) assert(!transport.expire(49) && transport.expire(50));
        else {
            ct.g2h[0] = 0x1003;
            ct.rx.tail = 4;
            assert(!transport.receive());
        }
        assert(!transport.registerLRC(1,0x900000,0));
    }
    puts("GuCPhysCT: 6 KLVs, 1024/32768 dwords, wrap both ways, full/status/corruption/timeout OK");
}

struct Import {
    int fail = -1, refs = 0;
    Pages pages() {
        return {this, [](void *d, unsigned) {
            auto &p = *static_cast<Import *>(d);
            if (p.fail == -2) return false;
            ++p.refs;
            return true;
        }, [](void *d, unsigned off) -> uint64_t {
            return int(off/4096) == static_cast<Import *>(d)->fail ? 0 : 0x20000000+off*2;
        }, [](void *d) { auto &n=static_cast<Import *>(d)->refs; --n; assert(!n); }};
    }
};
static void resources() {
    Graphics gpu(mmio());
    sim.regs = {{0xc050,65537},{0xc340,16385}};
    uint32_t css[130] = {6,225,0,0,0x8086,0,227,96,96,1};
    css[16] = 0x463500;
    Boot b{reinterpret_cast<uint8_t *>(css),sizeof(css),0x800000,0x900000,
           0xa00000,&ct,[](void *) { ++stopped; }};
    // Delayed completion without an interrupt source or a Family2 lock.
    auto delayed=mmio();
    delayed.delayUS=[](unsigned us) {
        if (us!=1000) return;
        ct.g2h[0]=3;
        ct.g2h[1]=0x90001002;
        ct.g2h[2]=ct.g2h[3]=1;
        ct.rx.tail=4;
    };
    Graphics cold(delayed);
    assert(cold.start(b) && cold.awaitPrimary() && cold.ready() && ct.rx.head==4);
    assert(cold.stop() && stopped==1);
    stopped=0;
    Memory memory{sim};
    XeHardwareOwner owner;
    Boot image = b;
    image.ct = nullptr;
    image.ctGGTT = image.firmwareGGTT;
    assert(!owner.acquire(memory.allocator(),image));
    image.ctGGTT = 0xa00000;
    for (memory.fail = 11; memory.fail <= 15; ++memory.fail) {
        assert(!owner.acquire(memory.allocator(),image));
        memory.clean();
    }
    memory.fail = 0;
    assert(owner.acquire(memory.allocator(),image) && owner.boot.ct && memory.ctPinned);
    owner.release();
    memory.clean();
    assert(gpu.start(b) && ct.tx.tail == 17 && ct.h2g[1] == 0x20004502 && ct.h2g[14] == 0x20001001);
    ct.g2h[0] = 3; ct.g2h[1] = 0x90001002; ct.g2h[2] = ct.g2h[3] = 1;
    ct.rx.tail = 4;
    auto &r = sim.regs;
    r[0x190008] = r[0x190010] = r[0x190018] = 1;
    r[0x190060] = 0x80048000;
    AddressSpace as(0x100000);
    assert(interrupt(mmio(), gpu, as, {}) && gpu.ready() && ct.rx.head == 4);
    assert(as.open(5) && as.open(6) && as.open(8));
    Resource res;
    Import p;
    constexpr auto va = PPGTT::limit-32*4096;
    assert(validBackingSize(0,0,512ull<<20,512ull<<20));
    assert(validBackingSize(0,4097,8192,8192) && validBackingSize(0,4097,0,8192));
    assert(validBackingSize(0x82,0,0,64ull<<20));
    assert(!validBackingSize(0x82,0,0,(512ull<<20)+4096));
    assert(!validBackingSize(0,0,0,4096) && !validBackingSize(0,0,8192,4096));
    assert(!validBackingSize(0,0,4096,8192) && !validBackingSize(0,0,17,17));
    for (int fault = -2; fault < 32; ++fault) {
        if (fault == -1) continue;
        p.fail = fault;
        assert(!res.prepare(as,&p,va,32*4096,p.pages()) && !p.refs && as.tables() == 1 && !as.entry(va));
    }
    p.fail = -1;
    assert(res.prepare(as,&p,va,32*4096,p.pages()) && res.prepare(as,&p,va,32*4096,p.pages()));
    assert(!res.prepare(as,&p,va,4096,p.pages()) && !res.prepared(va+4096) && res.prepared(va) == &p);
    assert(!res.prepare(as,&res,va,4096,p.pages()) && p.refs == 1 && !res.handle(&res));
    for (int i = 0; i < 32; ++i) assert(as.entry(va+i*4096) == 0x2000001bu+i*8192);
    assert(as.createShmem(4096) && as.createShmem(4096) && as.notify());
    XeSegment segment{};
    segment.list.resources = segment.list.groups = segment.list.used = 1;
    segment.list.ids[0] = res.handle(&p);
    segment.list.end = segment.command.bytes = sizeof(segment.command);
    segment.command.opcode = 2;
    auto stage = [](void *, uint64_t root, uint64_t token) -> uint64_t {
        assert(root == 0x100000 && token == 1);
        return 100;
    };
    auto *cmd = &segment.command;
    assert(!res.submit(gpu,&res,cmd,cmd+1,nullptr,stage));
    assert(!res.submit(gpu,&p,cmd,cmd,nullptr,stage));
    cmd->timestamp = 1;
    assert(!res.submit(gpu,&p,cmd,cmd+1,nullptr,stage));
    cmd->timestamp = 0;
    assert(res.submit(gpu,&p,cmd,cmd+1,nullptr,stage));
    assert(res.complete(&p) && res.complete(&p) && !res.handle(&p) && p.refs == 1);
    assert(!res.prepare(as,&p,va,32*4096,p.pages()));
    assert(as.complete(gpu,1));
    res.reap();
    assert(!p.refs && as.tables() == 1);
    assert(res.prepare(as,&p,va,32*4096,p.pages()));
    assert(!as.submit(gpu,&segment,sizeof(segment),200));
    segment.list.ids[0] = res.handle(&p);
    assert(as.submit(gpu,&segment,sizeof(segment),200));
    assert(res.close(as,gpu) && stopped == 1 && !p.refs && !as.entry(va) && as.tables() == 1);
    puts("Resource: 33 injected failures, 32 scatter PAT3 pages at 48-bit ceiling, defer/reap/death refs=0");
}

static void display() {
    auto &r = sim.regs;
    r = {{0x60000,(3249u<<16)|2879},{0x6000c,(2047u<<16)|1919},
         {0x70008,0xc0000000},{0x60400,0x8a100006},{0x60410,0x41},{0x70030,0x01000020},
         {0x70180,0x84000008},{0x7019c,0x100000},{0x701ac,0x100000},
         {0x60900,0x40000010},{0x45504,0x100}};
    Pipe state{};
    int resource, event;
    assert(state.bind(&resource) && !state.bind(&event));
    Transaction tx(mmio(), &state, [](void *ctx, uint64_t id) {
        auto &pipe = *static_cast<Pipe *>(ctx);
        assert(pipe.latch(id) && !pipe.latch(id) && !pipe.signal(ctx));
        assert(pipe.signal(pipe.pending.event) && !pipe.signal(nullptr));
    });
    VBlank irq;
    auto blank = [&](unsigned n) {
        r[0x44200] = 0x80010000;
        r[0x44408] = 1;
        r[0x70040] = n;
        return irq.handle(mmio(),tx,0x10000,n*PanelMode::frameNs);
    };
    IdleWindow w{true,true,true,true,true,true,true,true,true,true,6};
    auto beforeIdle=fbCounters.snapshot();
    assert(!tx.requestIdle(w) && blank(1) == Panel::Result::Idle);
    r[0x45504] = 0x108;
    assert(!tx.requestIdle(w) && r[0x45504] == 0x108);
    r[0x45504] = 0x100;
    w.dmcLoaded = false;
    assert(tx.requestIdle(w));
    r[0x60940] = 8u<<28;
    assert(tx.requestIdle(w) && r[0x45504] == 0x100);
    r[0x60940] = 0;
    assert(tx.activity());
    w.dmcLoaded = true;
    w.clean = false;
    assert(!tx.requestIdle(w));
    w.clean = true;
    r[0x43208] = 1u<<31;
    assert(!tx.requestIdle(w));
    r[0x43208] = 0;
    assert(tx.requestIdle(w) && r[0x60900] == 0xc0000010 && r[0x45504] == 0x100);
    r[0x60940] = 8u<<28;
    assert(tx.requestIdle(w) && r[0x45504] == 0x102);
    assert(!tx.activity() && r[0x45504] == 0x100 && r[0x60900] == 0x40000010);
    r[0x60940] = 0;
    assert(tx.status().exitTimeouts==1 && tx.status().psrRequested());
    assert(tx.activity() && !tx.status().psrRequested()); // cursor invalidation
    r[0x43208]=1u<<31;
    assert(!tx.activity() && tx.status().compressionBlocks>=1 && r[0x43208]==1u<<31);
    r[0x43208]=0;
    w.dc = 5;
    assert(tx.requestIdle(w));
    r[0x60940] = 3u<<28;
    assert(tx.requestIdle(w) && r[0x45504] == 0x101);
    r[0x60940] = 0;
    Flip flip{&event,1,500,0x2000000};
    assert(state.submit(&tx,flip) && !state.signal(&event) && !state.latch(2));
    assert(tx.submitTransaction(flip.fence,flip.ggtt,flip.guard) && !tx.requestIdle(w));
    assert(r[0x45504] == 0x100 && r[0x60900] == 0x40000010);
    assert(tx.produced(1,PanelMode::frameNs+100));
    r[0x701ac] = flip.ggtt;
    assert(blank(2) == Panel::Result::Latched && !state.transaction && tx.idle());
    auto afterLatch=fbCounters.snapshot();
    assert(afterLatch.value[FbCounters::psr2_entries]==beforeIdle.value[FbCounters::psr2_entries]+3);
    assert(afterLatch.value[FbCounters::fbc_active]==beforeIdle.value[FbCounters::fbc_active]+1);
    assert(afterLatch.value[FbCounters::bpc10_active]==beforeIdle.value[FbCounters::bpc10_active]+1);
    assert(state.completed == &tx);
    assert(state.submit(&tx,flip) && !state.completed);
    state.cancel();
    assert(!state.signal(&event) && !state.completed);
    assert(state.submit(&tx,flip) && state.retireCancelled() && state.completed==&tx);
    assert(!state.transaction && !state.latched && !state.signal(&event) && !state.retireCancelled());
    assert(tx.stats().latched == 1 && !tx.stats().missed && !tx.stats().lateFence);
    irq.rebase();
    r[0x44200]=0x80010000;
    r[0x44408]=1;
    r[0x70040]=0;
    assert(irq.handle(mmio(),tx,0x10000,3*PanelMode::frameNs)==Panel::Result::Idle && irq.count()==3);
    // A coalesced second VBlank must not look like a stuck level source.
    auto queued=mmio();
    queued.store=[](void *ctx,uint32_t reg,uint32_t value) {
        Sim::write(ctx,reg,value);
        if (reg==0x44408 && !sim.regs[0x70040]++) sim.regs[reg]|=1;
    };
    r[0x44200]=0x80010000;
    r[0x44408]=5; // an unrelated bit must survive
    irq.handle(queued,tx,0x10000,4*PanelMode::frameNs);
    assert(r[0x44408]==4 && r[0x70040]==2);
    puts("Pipe A: PSR2, DC6 cursor exit, DC5 flip exit, 10-bit FBC blocked, IRQ latch=1 missed=0 lateFence=0");
}
int main() { rings(); resources(); display(); }
