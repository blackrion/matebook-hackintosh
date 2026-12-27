// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/core/DualDisplay.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <atomic>

using namespace xe;
static void checksum(uint8_t *p) {
    p[127]=0;
    for (unsigned i=0;i<127;i++) p[127]-=p[i];
}
// Force overlap even if the host scheduler would finish all HPD cycles
// before the first vblank. Only the fixture shares this clock.
static std::atomic<unsigned> phase{0};
static void awaitPhase(unsigned n) {
    while (phase.load()<n) std::this_thread::yield();
}
static void external() {
    uint8_t edid[256]={0,255,255,255,255,255,255,0};
    edid[18]=1; edid[19]=4; edid[20]=128;
    uint8_t dtd[]={0x02,0x3a,0x80,0x18,0x71,0x38,0x2d,0x40,88,44,0x45,0};
    memcpy(edid+54,dtd,sizeof(dtd));
    checksum(edid);
    ExternalPipe b;
    const auto delay=b.debounceNs;
    uint64_t old=0;
    for (unsigned i=0;i<100;i++) {
        awaitPhase(4*i);
        auto port=i%2 ? b.DP : b.HDMI;
        uint64_t t=i*10*delay;
        b.hpd(port,true,t);
        b.hpd(port,false,t+1);
        b.hpd(port,true,t+2);
        assert(!b.settle(t+delay,edid,128,true) && b.status()==b.Debouncing);
        assert(b.settle(t+delay+2,edid,128,true) && b.status()==b.Active);
        assert(b.timing().width==1920 && b.timing().height==1080 && b.timing().clockKHz==148500);
        assert(b.queueFlip(1) && !b.complete(old,1) && b.complete(b.epoch(),1));
        assert(b.queueFlip(2) && b.resources()==2);
        phase.store(4*i+1);
        awaitPhase(4*i+2);
        old=b.epoch();
        b.hpd(port,false,t+2*delay);
        assert(!b.complete(old,2) && !b.resources());
        assert(b.settle(t+3*delay,nullptr,0,false) && b.status()==b.Detached);
        edid[127]^=1;
        b.hpd(port,true,t+4*delay);
        assert(b.settle(t+5*delay,edid,128,true) && b.status()==b.Rejected && !b.queueFlip(1));
        edid[127]^=1;
        b.hpd(port,true,t+6*delay);
        assert(b.settle(t+7*delay,edid,128,false) && !b.resources());
        phase.store(4*i+3);
    }
    edid[126]=1;
    checksum(edid);
    edid[128]=2;
    uint64_t t=1001*delay;
    for (unsigned n : {127u,128u,256u}) {
        b.hpd(b.DP,true,t);
        assert(b.settle(t+delay,edid,n,true) && b.status()==b.Rejected);
        t+=2*delay;
    }
    checksum(edid+128);
    edid[54]=edid[55]=0;
    checksum(edid);
    b.hpd(b.HDMI,true,t);
    assert(b.settle(t+delay,edid,256,true) && b.status()==b.Rejected && !b.resources());
}
int main() {
    PanelPolicy p;
    assert(p.update(p.RGB10A2,false,true,true)==p.Off);
    assert(p.update(p.RGB10A2,true,true,true)==p.PSR2);
    assert(p.update(p.BGRA8Opaque,false,true,true)==p.Off);
    assert(p.update(p.BGRA8Opaque,false,true,true)==p.FbcCandidate);
    assert(p.update(p.BGRA8Opaque,true,true,true)==p.Off);
    assert(p.update(p.BGRA8Opaque,true,true,true)==p.PSR2);
    assert(p.update(p.BGRA8Opaque,true,false,true)==p.Off);
    assert(p.update(p.BGRA8Opaque,false,false,false)==p.Off);
    std::thread hotplug(external);
    FbCounters bank;
    InternalPipe a(bank);
    constexpr uint64_t frames=6000, period=PanelMode::frameNs;
    for (uint64_t i=1;i<=frames;i++) {
        unsigned base=4*((i-1)/60);
        if (i%60==1) awaitPhase(base+1);
        if (i%60==31) awaitPhase(base+3);
        assert(a.queueFlip(i,i) && a.produced(i));
        assert(a.vblank(i,i*period+(i%2)*100)==i);
        if (i%60==30) phase.store(base+2);
        if (i%60==0) phase.store(base+4);
    }
    hotplug.join();
    auto s=bank.snapshot();
    assert(!a.pending() && !s.value[bank.vbl_miss] && !s.value[bank.late_flip]);
    assert(s.value[bank.intervals]==frames-1 && s.value[bank.jitter_ns]==100*(frames-1) && a.peakJitterNs()==100);
    assert(a.queueFlip(frames+1,frames+1) && !a.vblank(frames+1,(frames+1)*period));
    assert(a.produced(frames+1) && a.vblank(frames+2,(frames+2)*period)==frames+1);
    assert(!a.vblank(frames+2,(frames+2)*period));
    s=bank.snapshot();
    assert(s.value[bank.late_flip]==1 && s.value[bank.late_prod]==1 && s.value[bank.vbl_miss]==1);
    printf("Pipe B 100 HPD cycles, Pipe A 6000/6000 period=%llu ns jitter=100 ns, injected late=miss=1, policy passed\n",period);
}
