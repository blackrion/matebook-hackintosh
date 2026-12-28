// SPDX-License-Identifier: MIT
#include "Memory.hpp"
#include "../XeGraphics/core/Backing.hpp"
#include "../XeGraphics/core/AccelConfig.hpp"
#include "../XeGraphics/core/KernelScanout.hpp"
#include "../XeGraphics/hw/Interrupt.hpp"
#include "../XeFramebuffer/hw/VBlank.hpp"
#include "../XeGraphics/core/Lifecycle.hpp"
#include "../XeFramebuffer/core/Transaction.hpp"
extern "C" {
#include "../XeMTLDriver/IOAccel.h"
}
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace xe;
alignas(4096) static uint8_t page[2][4096];
static unsigned pages, refs;
static Backing resource;
static XeChannel channel{17, 42, {}, {}};
static Sim sim;
static Graphics gpu(sim.io());
static XeHardwareOwner hardware;
static AddressSpace &space() { return *hardware.space; }
static uint64_t latched;
static Transaction display(sim.io(), &latched, [](void *p, uint64_t id) {
    *static_cast<uint64_t *>(p) = id;
});
constexpr uint64_t frame = PanelMode::frameNs;
constexpr uint32_t surface = 0x2000000, backing = 0x4000000, bytes = 2880*1920*4;
static_assert(bytes % PPGTT::page == 0);

static void consumeH2G(uint32_t action, unsigned length) {
    uint32_t msg[12];
    unsigned n;
    uint16_t fence;
    assert(gpu.guc.h2g.get(msg, 12, n, fence, true) == CTB::ok);
    assert(n == length && msg[0] == action && fence);
}

static kern_return_t openPort(io_service_t, task_port_t, uint32_t type, io_connect_t *out) {
    assert(gpu.ready() && space().open(type));
    *out = type;
    return 0;
}

static kern_return_t call(mach_port_t port, uint32_t sel, const uint64_t *in, uint32_t count,
                          const void *data, size_t length, uint64_t *, uint32_t *,
                          void *reply, size_t *capacity) {
    assert(implemented(port, sel));
    assert(accepts(route(port, sel), count, length, capacity ? *capacity : 0, false));
    switch (route(port, sel)) {
    case Method::Config:
    case Method::Name:
        assert(capacity && *capacity == 64);
        memset(reply, 0, 64);
        if (sel) {
            struct { const char *name; unsigned char defaults[0x48]; } config{};
            memset(config.defaults,0xa5,sizeof(config.defaults));
            xe::populateConfig(&config);
            assert(config.name);
            for (unsigned i=0;i<sizeof(config.defaults);++i)
                assert(config.defaults[i]==(i==0x47-sizeof(config.name) ? 1:0xa5));
            assert(!xe::allowClient(4,false) && xe::allowClient(4,true));
            for (unsigned i=0;i<10;++i) if (i!=4)
                assert(xe::allowClient(i,true)==(i==5 || i==6 || i==8));
            strncpy(static_cast<char *>(reply),config.name,64);
            static_cast<char *>(reply)[63]=0;
        }
        else *static_cast<uint8_t *>(reply) = 0x86;
        break;
    case Method::NewResource: {
        assert(capacity && length == 4 && *static_cast<const uint32_t *>(data) == bytes && *capacity == 4);
        auto bound=resource.bind(space(), surface, bytes, &refs, [](void *d, unsigned n) -> uint64_t {
            assert(n == bytes);
            ++*static_cast<unsigned *>(d);
            return backing;
        }, [](void *d) { --*static_cast<unsigned *>(d); }, *static_cast<uint32_t *>(reply));
        assert(bound);
        for (unsigned i = 0; i < bytes; i += 4096)
            assert(space().entry(surface+i) == ((backing+i) | (i < bytes / 65536 * 65536 ? 0x11b : 0x1b)));
        break;
    }
    case Method::CreateShmem:
        assert(capacity && count == 1 && *capacity == 16 && space().createShmem(*in));
        *static_cast<XeShmem *>(reply) = {uintptr_t(page[pages]), sizeof(page[0]), 77+pages};
        ++pages;
        break;
    case Method::DestroyShmem:
        assert(count == 1 && *in == 76+pages && space().destroyShmem());
        --pages;
        break;
    case Method::Submit: {
        assert(xeValidSubmit(data, length, 77, 78));
        for (size_t n = 0; n < length; ++n) assert(!xeValidSubmit(data, n, 77, 78));
        assert(!xeValidSubmit(data, length, 78, 77));
        auto decodePages = [&] {
            return space().submitPages(gpu, data, length, {77, page[0], 4096}, {78, page[1], 4096}, 2000000);
        };
        for (unsigned offset : {8u, 12u, 24u, 28u, 32u, 36u}) {
            page[1][offset] ^= 1;
            assert(!decodePages());
            page[1][offset] ^= 1;
        }
        assert(decodePages());
        assert(!resource.remove(space(), 1) && refs == 1);
        assert(!decodePages());
        break;
    }
    case Method::DeleteResource:
        assert(count == 1 && resource.remove(space(), *in));
        break;
    default: return kIOReturnUnsupported;
    }
    return 0;
}

static kern_return_t notify(mach_port_t port, uint32_t sel, mach_port_t wake, uint64_t *reference,
                            uint32_t n, const uint64_t *, uint32_t count, uint64_t *, uint32_t *) {
    assert(accepts(route(port, sel), count, 0, 0, true));
    assert(route(port, sel) == Method::Notify && wake == 17 && n == 1 && *reference == 42 && !count);
    return space().notify() ? 0 : kIOReturnBadArgument;
}

static kern_return_t decode(void *ctx, const void *reply, size_t len, uint32_t *id,
                            const void **commands, size_t *length) {
    assert(len == 4);
    *id = *static_cast<const uint32_t *>(reply);
    auto s = static_cast<XeSegment *>(ctx);
    assert(!xeEncodeSegment(*id, s));
    for (size_t i = 0; i < sizeof(*s); ++i) assert(!xeParseSegment(s, i));
    auto bad = *s;
    bad.list.used = 7;
    assert(!xeParseSegment(&bad, sizeof(bad)));
    bad = *s;
    bad.command.bytes = 12;
    assert(!xeParseSegment(&bad, sizeof(bad)));
    assert(channel.memory.address == uintptr_t(page[0]) && channel.second.address == uintptr_t(page[1]));
    static XeSubmitArgs args;
    assert(!xeEncodeSubmit(&channel, s, &args));
    *commands = &args;
    *length = sizeof(args);
    return 0;
}

static VBlank source;
static uint64_t stamp, woken, now;
static bool expire;
static unsigned retired;
static Panel::Result result;
static DisplayEdges edges;
static Events events{nullptr, [](void *) { return stamp; },
    [](void *, uint64_t token) { assert(!woken); woken = token; },
    &edges,
    &retired, [](void *p, uint64_t token) {
        assert(token == 1 && !woken);
        ++*static_cast<unsigned *>(p);
    }};
static bool gt(uint32_t identity) {
    auto &r = sim.regs;
    r[0x190008] = r[0x190010] = r[0x190018] = 1;
    r[0x190060] = identity;
    return interrupt(sim.io(), gpu, space(), events);
}
static Panel::Result blank(uint32_t seq, uint64_t ns, bool expired = false) {
    auto &r = sim.regs;
    r[0x190008] = 1;
    r[0x190010] = 0x10000;
    r[0x44200] = 0x80010000;
    r[0x44408] = 1;
    r[0x70040] = seq;
    now = ns;
    expire = expired;
    result = Panel::Result::Fault;
    assert(interrupt(sim.io(), gpu, space(), events));
    assert(!r[0x44408] && !r[0x190010] && r[0x190008] == 0x80000000);
    result = source.handle(edges, display, now, expire);
    return result;
}

static kern_return_t waitFence(void *, io_connect_t port, uint32_t timeout) {
    assert(port == 8 && timeout && gpu.guc.doorbells() == 3);
    consumeH2G(0x20001000, 2);
    using R = Panel::Result;
    assert(blank(1, frame) == R::Idle);
    assert(blank(1, frame+1) == R::Idle && !latched);
    assert(display.submitTransaction(1, surface, 500));
    assert(!display.submitTransaction(2, surface, 500));
    assert(blank(2, 2*frame) == R::Pending && !latched);
    stamp = 2;
    assert(gt(0x80000001) && !woken && retired == 0);
    stamp = 1;
    assert(gt(0x80000001) && woken == 1);
    assert(gt(0x80000001));
    assert(retired == 1);
    assert(display.produced(woken, 2*frame+10));
    auto &r = sim.regs;
    assert(r[0x7019c] == surface && r[0x70180] == 0x82101408 && r[0x70188] == 90);
    assert(blank(3, 3*frame) == R::Pending && !latched);
    r[0x701ac] = surface;
    assert(blank(4, 4*frame) == R::Latched && latched == 1 && display.idle());
    assert(display.stats().latched == 1 && display.stats().missed == 1 && display.stats().lateFence == 1);
    assert(display.submitTransaction(2, surface+bytes, 500));
    assert(display.produced(2, 4*frame+10));
    assert(blank(5, 5*frame, true) == R::Restoring);
    assert(blank(6, 6*frame) == R::Restored && display.idle());
    assert(latched == 1 && display.stats().latched == 1 && display.stats().lateFence == 1);
    return 0;
}

static kern_return_t closePort(io_connect_t port) {
    if (port == 6) assert(resource.close(space(), gpu));
    return 0;
}

static void kernelScanout() {
    static AddressSpace root(0x100000),user(0x200000,true),other(0x300000);
    KernelScanout scan;
    int map,foreign;
    constexpr uint64_t va=0x10000;
    auto dma=[](unsigned i) { return 0x4000000ull+i*8192; };
    assert(!scan.commit(user,&map,va,bytes,dma));
    assert(!scan.commit(root,&map,va+1,bytes,dma));
    assert(!scan.commit(root,&map,va,bytes,[&](unsigned i){ return i==3500 ? 0:dma(i); }));
    assert(root.tables()==1 && !scan.active());
    assert(scan.commit(root,&map,va,bytes,dma) && scan.owns(&map));
    scan.setPrepared(&foreign,true);
    assert(!scan.ready());
    scan.setPrepared(&map,true);
    assert(scan.ready());
    scan.setPrepared(&map,false);
    assert(scan.active() && !scan.ready());
    scan.setPrepared(&map,true);
    for (unsigned i=0;i<bytes/4096;++i) assert((root.entry(va+i*4096)&~4095ull)==dma(i));
    assert(!scan.commit(root,&foreign,va,bytes,dma));
    assert(!scan.commit(root,&map,va,bytes,[&](unsigned i){ return dma(i+(i==5399)); }));
    assert(!scan.release(other,&map) && !scan.resume(other) && !scan.release(root,&foreign));
    assert(scan.resume(root) && scan.commit(root,&map,va,bytes,dma));
    assert(scan.release(root,&map) && root.tables()==1 && !root.entry(va));
    assert(!scan.active() && !scan.ready() && !scan.release(root,&map) && scan.resume(root));
    assert(scan.commit(root,&foreign,va,bytes,dma) && !scan.ready());
    assert(scan.release(root,&foreign));
    puts("Family2 kernel scanout: 5400 scattered DMA pages, rollback, update, resume and release passed");
}

int main() {
    kernelScanout();
    assert(!accepts(route(5, 0), 0, 0, 63, false));
    assert(!accepts(route(6, 7), 1, 0, 8, false));
    assert(!accepts(route(8, 0), 0, 0, 0, false));
    assert(!accepts(route(8, 1), 0, 128, 8, false));
    assert(!implemented(6, 3) && !implemented(8, 2));
    sim.regs = {{0xc050,65537},{0xc340,16385},{0x60000,(3249u<<16)|2879},
        {0x6000c,(2047u<<16)|1919},{0x70008,0xc0000000},{0x60400,0x8a100006},
        {0x60410,0x41},{0x70030,0x01000020},{0x70180,0x84000008},
        {0x7019c,0x100000},{0x701ac,0x100000}};
    uint32_t css[130] = {6,225,0,0,0x8086,0,227,96,96,1};
    Boot b{reinterpret_cast<uint8_t *>(css), sizeof(css), 0x800000, 0x900000};
    css[16] = 0x463400;
    assert(!gpu.start(b) && sim.writes.empty());
    css[16] = 0x463500;
    Memory memory{sim};
    for (memory.fail = 1; memory.fail <= 10; ++memory.fail) {
        assert(!hardware.acquire(memory.allocator(), b));
        hardware.release();
        memory.clean();
    }
    memory.fail = 0;
    assert(hardware.acquire(memory.allocator(), b) && !hardware.acquire(memory.allocator(), b));
    assert(hardware.boot.css != b.css && !memcmp(hardware.boot.css, b.css, b.bytes));
    b = hardware.boot;
    sim.stuck = 0xc314;
    assert(!gpu.start(b) && !sim.regs[0xdfc]);
    sim.stuck = 0;
    assert(gpu.start(b) && !gpu.ready());
    consumeH2G(0x20004502, 12);
    consumeH2G(0x20001001, 3);
    uint32_t ack[] = {0x90001002,1,1};
    assert(gpu.guc.g2h.put(ack, 3, 2, false) == CTB::ok);
    assert(!gt(0) && !gt(0x81048000) && !gpu.ready());
    assert(gt(0x80048000) && gpu.ready() && !woken);
    XeSegment segment{};
    uint32_t reply;
    XeIdentity identity{};
    XeIO io{openPort, call, closePort, notify};
    XePacket packet{&bytes, 4, &reply, 4, &segment, decode, waitFence, 1000, &channel};
    assert(!xeTransaction(&io, 1, &identity, &packet));
    assert(identity.queried == 2 && !strcmp((char *)identity.name,"XeGraphics"));
    assert(!refs && !pages && !channel.second.address && !channel.memory.address && space().tables() == 1 && !space().entry(surface));
    AddressSpace aborted(0x180000);
    assert(aborted.open(5) && aborted.open(6) && aborted.open(8));
    auto prepare = [](void *d, unsigned) -> uint64_t {
        ++*static_cast<unsigned *>(d);
        return backing;
    };
    auto release = [](void *d) { --*static_cast<unsigned *>(d); };
    assert(!resource.bind(aborted, surface+1, bytes, &refs, prepare, release, reply) && !refs);
    assert(resource.bind(aborted, surface, bytes, &refs, prepare, release, reply) && refs == 1);
    assert(!resource.close(space(), gpu) && refs == 1);
    assert(aborted.createShmem(4096) && aborted.createShmem(4096) && aborted.notify());
    assert(aborted.submit(gpu, &segment, sizeof(segment), 3000000));
    assert(!aborted.complete(gpu, 1) && !aborted.destroyShmem());
    assert(resource.close(aborted, gpu) && !refs && aborted.tables() == 1 && !aborted.entry(surface));
    assert(gpu.guc.state() == GuCTransport::idle && !aborted.complete(gpu, 2));
    assert(gpu.stop() && gpu.stop() && !sim.regs[0xdfc] && !sim.regs[0xd84]);
    hardware.release();
    hardware.release();
    memory.clean();
    puts("owner: 10 faults clean, SubmitArgs 8+24, GT0 CT + RCS fence, Pipe A IRQ");
    puts("7D55 simulation: GuC 70.53.0, 5/6/8, 5400 PAT3 pages, 3 doorbells + 1 aborted, Tile4 82101408, latch=1 late=1, close/stop clean");
}
