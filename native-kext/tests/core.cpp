// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/PPGTT.hpp"
#include "../XeGraphics/core/Clients.hpp"
#include "../XeFramebuffer/core/Display.hpp"
#include <cassert>
#include <cstdio>

using namespace xe;
constexpr auto endVA = PPGTT::limit;

static void fourLevels() {
    PPGTT pt(0x100000);
    constexpr uint64_t va = (1ULL << 39) | (2ULL << 30) | (3ULL << 21) | (4ULL << 12);
    assert(pt.map(va, 0x200000, 4096));
    assert(pt.tables() == 4 && pt.entry(va, 3) == 0x10101b);
    assert(pt.entry(va, 2) == 0x10201b && pt.entry(va, 1) == 0x10301b);
    assert(pt.entry(va) == 0x20001b && pt.entry(va + 4096) == 0);
    assert(!pt.map(va, 0x300000, 4096) && pt.entry(va) == 0x20001b);
    assert(pt.map(va + 4096, 0x400000, 4096));
    assert(pt.unmap(va, 4096) && pt.tables() == 4);
    assert(!pt.unmap(va, 4096));
    assert(pt.unmap(va + 4096, 4096) && pt.tables() == 1);
    assert(!pt.entry(va, 3));
}
static void ps64() {
    PPGTT pt(0);
    assert(pt.map(endVA - 65536, 0x80000, 65536));
    for (unsigned i = 0; i < 16; ++i)
        assert(pt.entry(endVA - 65536 + i * 4096) == 0x8011b + i * 4096);
    assert(!pt.unmap(endVA - 4096, 4096));
    assert(pt.unmap(endVA - 65536, 65536) && pt.tables() == 1);
    assert(pt.map(4096, 0, 4096));
    assert(!pt.map(0, 0, 65536) && !pt.entry(0) && pt.entry(4096) == 0x1b);
    assert(!pt.unmap(0, 65536));
}
static void boundaries() {
    PPGTT pt(0);
    assert(!pt.map(1, 0, 4096) && !pt.map(0, 1, 4096));
    assert(!pt.map(4096, 0, 65536) && !pt.map(0, 4096, 65536));
    assert(!pt.map(0, 0, 0) && !pt.map(0, 0, 8192));
    assert(!pt.map(endVA, 0, 4096) && !pt.map(0, endVA, 4096));
    assert(!pt.unmap(~0ULL - 4095, 4096) && !pt.entry(endVA));
    assert(pt.map(endVA - 4096, endVA - 4096, 4096));
    assert(!PPGTT(endVA - 4096).map(0, 0, 4096));
}
static void poolExhaustion() {
    PPGTT pt(0);
    constexpr uint64_t branches=(PPGTT::capacity-1)/3;
    for (unsigned i = 0; i < branches; ++i) assert(pt.map(uint64_t(i) << 39, 0, 4096));
    assert(!pt.map(branches << 39, 0, 4096) && pt.tables() == 1+3*branches && !pt.entry(branches << 39, 3));
    assert(pt.unmap(0, 4096) && pt.map(branches << 39, 0, 4096));
}
static void routes() {
    assert(route(5, 0) == Method::Config && route(5, 24) == Method::Hardware);
    assert(route(6, 0) == Method::NewResource && route(6, 12) == Method::FenceMemory);
    assert(route(6, 264) == Method::Preferences && route(6, 260) == Method::Unknown);
    assert(route(8, 0) == Method::Notify && route(8, 1) == Method::Submit);
    assert(route(8, 6) == Method::Unknown && route(6, ~0u) == Method::Unknown);
    assert(route(5, 3) == Method::Unknown && route(33, 0) == Method::Unknown);
}
static void resources() {
    XeAccelSharedUserClient s;
    auto id = s.allocate();
    assert(id && !s.retain(0) && s.retain(id) && s.refs(id) == 2);
    assert(s.remove(id) && !s.remove(id) && !s.retain(id));
    assert(s.release(id) && !s.refs(id) && !s.release(id));
    auto next = s.allocate();
    assert(next && next != id);
    for (int i = 1; i < 32; ++i) assert(s.allocate());
    assert(!s.allocate());
    s.close();
    assert(!s.refs(next) && !s.allocate());
}
static void fences() {
    XeAccelSharedUserClient s;
    XeAccelCommandQueue q(s);
    auto id = s.allocate();
    assert(!q.submit(0));
    for (unsigned i = 1; i <= 8; ++i) assert(q.submit(id) == i);
    assert(!q.submit(id) && s.refs(id) == 9 && !q.complete(2));
    assert(q.complete(1) && !q.complete(1) && q.submit(id) == 9);
    assert(s.remove(id) && !q.submit(id));
    for (unsigned i = 2; i <= 9; ++i) assert(q.complete(i) && q.timeline() == i);
    assert(!s.refs(id));
    id = s.allocate();
    assert(q.submit(id)==10 && !q.cancel(9) && q.cancel(10));
    assert(q.timeline()==9 && !q.complete(10) && s.refs(id)==1);
    assert(q.submit(id)==11);
    q.close();
    assert(q.timeline() == 9 && !q.complete(11) && !q.submit(id) && s.refs(id) == 1);
}
static void session() {
    Session s;
    uint64_t out;
    assert(!s.open(8) && s.open(5) && !s.open(5));
    assert(s.externalMethod(5, 0, 0, out) && out == 0x7d558086);
    assert(!s.externalMethod(6, 0, 0, out) && s.open(6));
    assert(s.externalMethod(6, 0, 0, out));
    auto id = out;
    assert(s.open(8) && s.externalMethod(8, 1, id, out) && out == 1);
    assert(s.externalMethod(6, 6, id, out) && out == 2);
    assert(s.externalMethod(6, 1, id, out) && !s.externalMethod(6, 1, id, out));
    assert(!s.externalMethod(8, 1, id, out));
    s.close();
    assert(!s.complete(1) && !s.open(5) && !s.externalMethod(5, 0, 0, out));
}
static void panel() {
    PanelMode p;
    assert(p.valid() && p.frameNs == 8333346 && p.pitch == 11520);
    p.hz = 60;
    assert(p.valid());
    p.hz = 59;
    assert(!p.valid());
    p = {}; p.bpc = 8;
    assert(!p.valid());
    p = {}; p.tile4 = false;
    assert(!p.valid());
    p = {}; p.rgb10a2 = false;
    assert(!p.valid());
    p = {}; ++p.pitch;
    assert(!DisplayPipe().enqueueFlip(p, 1, 1));
}
static void flips() {
    DisplayPipe d;
    for (unsigned i = 1; i <= 4; ++i) assert(d.enqueueFlip({}, i, i));
    assert(!d.enqueueFlip({}, 5, 5) && d.pending() == 4);
    assert(d.produced(1) && !d.produced(1) && d.vblank(1) == 1);
    assert(!d.enqueueFlip({}, 5, 4) && d.enqueueFlip({}, 5, 5));
    for (unsigned i = 2; i <= 5; ++i) assert(d.produced(i) && d.vblank(i) == i);
    assert(!d.pending() && !d.vbl_miss() && !d.late_prod());
}
static void lateProducer() {
    DisplayPipe d;
    assert(d.enqueueFlip({}, 1, 10) && d.enqueueFlip({}, 2, 11) && d.produced(2));
    assert(!d.vblank(9) && !d.vblank(10) && !d.vblank(10));
    assert(d.late_prod() == 1 && d.vbl_miss() == 1 && d.pending() == 2);
    assert(d.produced(1) && d.vblank(11) == 1 && d.vblank(12) == 2);
    assert(d.vbl_miss() == 2 && d.late_prod() == 1);
    assert(!d.enqueueFlip({}, 3, 12) && d.enqueueFlip({}, 3, 13) && d.produced(3));
    assert(d.vblank(15) == 3 && d.vbl_miss() == 3 && d.late_prod() == 1);
}
int main() {
    void (*tests[])() = {fourLevels, ps64, boundaries, poolExhaustion, routes, resources,
                        fences, session, panel, flips, lateProducer};
    for (auto test : tests) test();
    printf("%zu core host tests passed\n", sizeof(tests) / sizeof(*tests));
}
