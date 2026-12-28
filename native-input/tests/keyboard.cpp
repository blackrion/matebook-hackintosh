// SPDX-License-Identifier: MIT
#include "../keyboard/Set1.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
using namespace flmh;

struct Host {
    Typing clock;
    uint8_t keys[29]{};
    unsigned media=0,reports=0,unknown=0;
    bool accept=true;
    bool held(unsigned usage) const { return keys[usage/8]&(1u<<(usage%8)); }
    void empty() const {
        for (auto b:keys) assert(!b);
        assert(!media);
    }
    static bool report(void *ctx,const uint8_t *p,unsigned n) {
        auto &host=*static_cast<Host *>(ctx);
        if (!host.accept) return false;
        ++host.reports;
        if (p[0]==1) {
            assert(n==30);
            memcpy(host.keys,p+1,29);
        } else {
            assert(n==3 && p[0]==2);
            host.media=p[1]+256u*p[2];
        }
        return true;
    }
    static void press(void *ctx,uint64_t now) { static_cast<Host *>(ctx)->clock.press(now); }
};

static void hotkeys() {
    Host h;
    constexpr EcBinding synthetic[]={{1,Fn::brighter},{2,Fn::dimmer},
                                     {3,Fn::keyboardBrighter},{4,Fn::keyboardDimmer}};
    Set1 k({&h,Host::report,Host::press},synthetic,4);
    for (unsigned i=0;i<12;i++) {
        uint8_t code=i<10 ? 0x3b+i : 0x57+i-10;
        assert(k.byte(code,1) && h.held(58+i) && !h.media);
        assert(k.byte(code|128,2));
        h.empty();
    }
    constexpr uint8_t scans[]={0x10,0x19,0x20,0x22,0x24,0x2e,0x30,0x66};
    constexpr unsigned usages[]={0xb6,0xb5,0xe2,0xcd,0xb7,0xea,0xe9,0x22a};
    for (unsigned i=0;i<sizeof scans;i++) {
        assert(k.byte(0xe0,3) && k.byte(scans[i],4) && h.media==usages[i]);
        assert(k.byte(0xe0,5) && k.byte(scans[i]|128,6));
        h.empty();
    }
    constexpr unsigned brightness[]={0x6f,0x70,0x79,0x7a};
    for (unsigned i=0;i<4;i++) {
        assert(k.ec(i+1,true,7) && h.media==brightness[i]);
        assert(k.ec(i+1,false,8));
        h.empty();
    }
    std::puts("PASS F1-F12, E0 media + selector ceiling, synthetic display/keyboard brightness");
}

int main() {
    hotkeys();
    Host h;
    constexpr EcBinding fixture[]={{0x1234,Fn::keyboardBrighter},{0x2345,Fn::dimmer}};
    Set1 k({&h,Host::report,Host::press,[](void *ctx,uint32_t raw){
        static_cast<Host *>(ctx)->unknown=raw;
    }},fixture,2);
    assert(k.byte(0x2a,1) && h.held(225) && !h.clock.recent(1,1));
    assert(k.byte(0x3a,2) && h.held(57) && h.clock.recent(2,1));
    assert(k.byte(0x3a,3) && h.reports==2 && !h.clock.recent(3,1));
    assert(k.byte(0xba,4) && !h.held(57) && k.byte(0xaa,5));
    uint8_t special[]={0xe0,0x2a,0xe0,0x37,0xe0,0xb7,0xe0,0xaa,
                       0xe1,0x1d,0x45,0xe1,0x9d,0xc5};
    assert(k.receive(special,sizeof special,6) && h.reports==8);
    h.empty();
    assert(!h.unknown && !k.ec(0xabcd,true,7) && h.unknown==0x1abcd);
    assert(!k.ec(0xabcd,false,7) && h.unknown==0x2abcd);
    assert(!k.ec(0,true,7) && k.ec(0x1234,true,8) && h.media==0x79);
    assert(k.ec(0x1234,false,9) && k.ec(0x2345,true,10) && h.media==0x70);
    assert(k.ec(0x2345,false,11) && !h.clock.recent(11,5));
    uint8_t mods[]={0x1d,0x2a,0x38,0xe0,0x5b,0xe0,0x1d,0x36,0xe0,0x38,0xe0,0x5c};
    assert(k.receive(mods,sizeof mods,12));
    for (unsigned u=224;u<232;u++) assert(h.held(u));
    assert(k.releaseAllKeys());
    for (unsigned b=1;b<=0x53;b++) {
        assert(k.byte(uint8_t(b),12+b) && k.byte(uint8_t(b|128),12+b));
        h.empty();
    }
    uint8_t chord[]={0x1d,0x1e,0xe0,0x38,0xe0,0x48,0xe0,0x20};
    uint8_t overflow[65]{};
    for (unsigned i=0;i<200;i++) {
        uint64_t t=100+uint64_t(i)*40000000;
        assert(k.receive(chord,sizeof chord,t));
        assert(h.held(224) && h.held(4) && h.held(230) && h.held(82) && h.media==0xe2);
        assert(k.byte(0xe0,t+1) && k.releaseAllKeys()); // sleep during E0
        h.empty();
        assert(k.releaseAllKeys() && k.byte(0x1e,t+2) && h.held(4)); // wake
        assert(!k.receive(overflow,sizeof overflow,t+3));
        h.empty();
        assert(k.receive(chord,sizeof chord,t+4) && !k.byte(0x7f,t+5));
        h.empty();
        for (unsigned j=0;j<64;j++) assert(!k.byte(j&1 ? 0 : 0xff,t+6+j));
        for (uint8_t bad:{0xe0,0xe1,0xff,0x00}) {
            assert(k.receive(chord,sizeof chord,t+75));
            assert(k.byte(0xe0,t+76) && !k.byte(bad,t+77));
            h.empty();
            assert(k.byte(0xe1,t+78) && k.byte(0x1d,t+79) && !k.byte(bad,t+80));
            h.empty();
        }
        assert(k.byte(0x1e,t+100));
        h.accept=false;
        assert(!k.byte(0x9e,t+101));
        h.accept=true;
        assert(k.tick(t+102));
        h.empty();
        assert(k.byte(0xe0,t+103) && k.byte(0x1d,t+50103));
        assert(h.held(224) && !h.held(228));
        assert(k.byte(0x1e,t+20000000) && k.tick(t+30050103));
        h.empty();
    }
    Typing shared;
    std::thread writer([&] { for (unsigned i=1;i<=100000;i++) shared.press(i); });
    for (unsigned i=1;i<=100000;i++) {
        shared.press(i/2);
        (void)shared.recent(i,250000);
    }
    writer.join();
    assert(shared.recent(100000,1) && !shared.recent(99999,1));
    std::puts("PASS Set-1 + EC fixtures, 200 sleep/wake cycles, overflow, 12800 bad bytes, release retry, timeout, concurrent clock");
}
