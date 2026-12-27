// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/core/FbCounters.hpp"
#include "../XeGraphics/core/Recovery.hpp"
#include "../XeFramebuffer/core/DisplayPipeSync.hpp"
#include <cassert>
#include <cstdio>

using namespace xe;

static void ring(bool h2g) {
    CTB ring;
    uint32_t data[255]{}, out[255]{};
    uint16_t fence = 0;
    unsigned n = 0;
    for (unsigned i = 0; i < 255; i++) data[i] = i + 1;
    assert(ring.get(out, 255, n, fence, h2g) == CTB::empty);
    assert(ring.put(data, 0, 0, h2g) == CTB::invalid);
    assert(ring.put(data, 256, 0, h2g) == CTB::invalid);
    assert(ring.put(data, 255, 65535, h2g) == CTB::ok);
    assert(ring.put(data, 254, 0, h2g) == CTB::ok);
    assert(ring.put(data, 1, 1, h2g) == CTB::full && ring.tail == 511);
    assert(ring.get(out, 254, n, fence, h2g) == CTB::invalid && !ring.head);
    assert(ring.get(out, 255, n, fence, h2g) == CTB::ok && fence == 65535 && n == 255);
    for (unsigned i = 0; i < n; i++) assert(data[i] == out[i]);
    assert(ring.put(data, 3, 1, h2g) == CTB::ok && ring.tail == (h2g ? 4u : 3u));
    assert(ring.get(out, 255, n, fence, h2g) == CTB::ok && !fence && n == 254);
    assert(ring.get(out, 255, n, fence, h2g) == CTB::ok && fence == 1 && n == 3 && out[2] == 3);
    ring.head = CTB::size;
    assert(ring.get(out, 255, n, fence, h2g) == CTB::broken);
    ring.reset();
    ring.tail = 2;
    ring.words[0] = 3;
    assert(ring.get(out, 255, n, fence, h2g) == CTB::broken);
}

static void context() {
    GuCTransport g;
    uint32_t msg[12], ack[] = {0x90001002, 7, 1};
    uint16_t fence;
    unsigned n;
    assert(!g.registerLRC(7, 1, 4) && !g.schedule(1, 10));
    assert(g.registerLRC(7, 0x1000, 4) && !g.registerLRC(7, 0x2000, 0));
    assert(g.h2g.get(msg, 12, n, fence, true) == CTB::ok && n == 12 &&
           msg[0] == 0x20004502 && msg[2] == 7 && msg[10] == 0x1119);
    assert(g.enable(10) && !g.expire(9) && g.expire(10));
    assert(g.state() == GuCTransport::idle && g.h2g.head == g.h2g.tail);
    assert(g.registerLRC(8, 0x2000, 0) && g.enable(20));
    assert(g.g2h.put(ack, 3, 0, false) == CTB::ok && !g.receive() && g.resets() == 2);
    for (unsigned i = 0; i < 2; i++) {
        assert(g.registerLRC(7, 0x1000, 4) && g.enable(30) && !g.receive());
        assert(g.g2h.put(ack, 3, 0, false) == CTB::ok && g.receive());
        assert(!g.schedule(i, 40) && g.schedule(i+1, 40) && !g.retire(i));
        if (!i) assert(g.expire(40));
        else assert(g.retire(2) && !g.expire(40));
    }
    assert(g.doorbells() == 10 && g.resets() == 3);
    g.h2g.status = 1;
    assert(!g.schedule(3, 50) && g.state() == GuCTransport::idle && g.resets() == 4);
}

static void display() {
    DisplayPipeSync p;
    auto before=fbCounters.snapshot();
    constexpr auto f = PanelMode::frameNs;
    assert(!p.arm(1, 100) && !p.vblank(1, f));
    assert(!p.arm(1, f) && p.arm(2, 100) && !p.arm(3, 100));
    assert(p.signal(1, f + 1) && !p.signal(1, f + 2));
    assert(p.signal(2, 2*f - 100) && p.signal(3, 2*f - 1));
    assert(p.vblank(2, 2*f) == 2 && !p.stats().phaseErrorNs);
    assert(p.arm(4, 100) && p.signal(4, 3*f - 99) && !p.vblank(3, 3*f));
    assert(!p.vblank(3, 4*f) && p.vblank(4, 4*f + 9) == 4 && p.stats().phaseErrorNs == 9);
    assert(p.arm(5, 1) && !p.vblank(5, 5*f) && !p.vblank(6, 6*f));
    assert(p.signal(5, 6*f+1) && p.vblank(7, 7*f) == 5);
    assert(!p.vblank(UINT64_MAX, 8*f) && !p.vblank(9, 9*f));
    assert(p.stats().missed == 2 && p.stats().lateFence == 2 && p.stats().skipped == 1 &&
           p.stats().latched == 3);
    assert(p.signal(6, 9*f+1) && p.arm(6, 100) && p.vblank(10, 10*f) == 6);
    assert(!p.arm(6, 100));
    auto after=fbCounters.snapshot();
    for (unsigned i=0; i<3; ++i) assert(after.value[i]==before.value[i]+2);
}

static void replay() {
    using R=Recovery;
    Counters bank;
    R queues(bank);
    GuCTransport guc;
    auto client=queues.open(), ws=queues.open();
    auto guilty=queues.submit(R::CCS0,client);
    auto survivor=queues.submit(R::CCS0,ws);
    auto display=queues.submit(R::RCS0,ws);
    assert(queues.submit(R::RCS0,client)); // pending only, no RCS reset
    auto bind=[&](uint16_t id) {
        uint32_t ack[]={0x90001002,id,1};
        assert(guc.registerLRC(id,0x1000,4) && guc.enable(20));
        assert(guc.g2h.put(ack,3,0,false)==CTB::ok && guc.receive());
    };
    bind(7);
    assert(guc.schedule(guilty,40) && !queues.timeout(R::CCS0,guc,39));
    assert(!queues.timeout(R::RCS0,guc,40) && queues.timeout(R::CCS0,guc,40));
    assert(guc.state()==GuCTransport::idle && !queues.submit(R::RCS0,client));
    assert(queues.head(R::RCS0).fence==display && queues.retire(R::RCS0,queues.head(R::RCS0)));
    assert(!queues.head(R::RCS0).fence && queues.acknowledge(R::CCS0,R::Quiescing,true));
    assert(queues.acknowledge(R::CCS0,R::Resetting,true));
    bind(8);
    assert(queues.acknowledge(R::CCS0,R::Rebinding,guc.state()==GuCTransport::ready));
    assert(queues.head(R::CCS0).fence==survivor && guc.schedule(survivor,80));
    assert(!guc.retire(guilty) && guc.retire(survivor) && queues.retire(R::CCS0,queues.head(R::CCS0)));
    assert(queues.close(ws) && queues.close(client) && guc.resets()==1);
    assert(bank.snapshot().value[Counters::reset]==1);
}

int main() {
    replay();
    ring(true);
    ring(false);
    context();
    display();
    puts("H2G, G2H, LRC recovery and display sync passed");
}
