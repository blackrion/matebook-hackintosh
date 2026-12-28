// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/hw/Panel.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <unordered_map>
#include <vector>
using namespace xe;

#include "Sim.hpp"
static unsigned spins,sleeps,elapsed;
static void wake() {
    Sim stuck;
    auto slow=stuck.io();
    slow.delayUS=[](unsigned us) {
        elapsed+=us;
        if (us==1) ++spins;
        else ++sleeps;
    };
    assert(!slow.poll(0x941c,1,1,5000000));
    assert(spins==100 && sleeps==5000 && elapsed==5000000);
    Sim s;
    Forcewake f(s.io());
    assert(!f.acquire(2) && !f.release(0));
    assert(f.acquire(0) && f.acquire(0) && f.acquire(1));
    assert(s.writes == std::vector<uint32_t>({0xa188,0xa278,0x38a188}));
    assert(f.release(0) && s.writes.size() == 3);
    assert(f.release(1) && f.release(0) && !s.regs[0x380dfc] && !s.regs[0xd84]);
    s.stuck = 0xa278;
    assert(!f.acquire(0) && !s.regs[0xdfc] && !f.release(0));
    s.stuck = 0;
    assert(f.acquire(1));
    s.stuck = 0x38a188;
    assert(!f.release(1) && !f.acquire(1));
    s.regs[0xdfc] = ~0u;
    s.stuck = 0xa188;
    assert(!f.acquire(0));
}

static void firmware() {
    uint32_t d[130] = {6,225,0,0,0x8086,0,227,96,96,1};
    d[16] = 70<<16;
    const auto *raw = reinterpret_cast<uint8_t *>(d);
    Firmware fw{};
    assert(parseFirmware(raw,sizeof(d),false,fw) && fw.upload == 136 && fw.rsa == 384);
    assert(!parseFirmware(raw,sizeof(d)-1,false,fw));
    assert(!parseFirmware(raw,127,false,fw));
    for (auto i : {0,1,4,6,7,8,9,16,30}) {
        auto old = d[i];
        d[i] = ~0u;
        assert(!parseFirmware(raw,sizeof(d),false,fw));
        d[i] = old;
    }
    uint32_t cpd[140] = {0x44504324,1,16u<<16,0,0x5f637568,0x7766,0,40,136};
    __builtin_memcpy(cpd+10,d,sizeof(d));
    auto *image = reinterpret_cast<uint8_t *>(cpd);
    assert(parseFirmware(image,sizeof(cpd),true,fw) && fw.offset == 40);
    assert(!parseFirmware(image,sizeof(cpd)-1,true,fw));
    cpd[7] = 39;
    assert(!parseFirmware(image,sizeof(cpd),true,fw));
    cpd[1] = ~0u;
    assert(!parseFirmware(image,sizeof(cpd),true,fw));
    Partition p;
    assert(partition(136,136,0,0,p) && p.base == 32768 && p.base+p.size == 4157440);
    constexpr unsigned locked=(8u<<20)-(36u<<10)-32768+1;
    assert(partition(136,136,locked,32769,p) && p.base==32768 && p.size==locked-1);
    assert(!partition(136,136,locked+4096,32769,p) && !partition(136,136,locked,32768,p));
    assert(!partition(4u<<20,0,0,0,p) && !partition(136,0,~0u,~0u,p));
    assert(!partition(136,136,1,0,p) && !partition(~0u,0,0,0,p));
    assert(!partition(136,~0u,0,0,p) && !partition(136,136,65537,16385,p));
    Sim s;
    assert(!uploadGuC(s.io(),raw,sizeof(d),0x800000) && s.writes.empty());
    s.regs[0xc050] = 65537;
    s.regs[0xc340] = 16385;
    assert(uploadGuC(s.io(),raw,sizeof(d),0x800000));
    assert(s.regs[0xc200] == 0x800088 && s.regs[0xc310] == 136 && s.regs[0xc314] == 0x100000);
    for (auto status:{0x7400u,0xf000u|(0x13u<<1),~0u}) {
        auto bus=s.io();
        s.regs[0xc000]=status;
        bus.store=[](void *p,uint32_t r,uint32_t v) {
            auto &regs=static_cast<Sim *>(p)->regs;
            regs[r]=r==0xc314 ? v&~1u : v;
        };
        bus.delayUS=[](unsigned) { assert(false); };
        assert(!uploadGuC(bus,raw,sizeof(d),0x800000));
    }
    s.stuck = 0xc314;
    assert(!uploadGuC(s.io(),raw,sizeof(d),0x800000) && s.regs[0xc314] == 0x100000);
}

static void flips() {
    Sim s;
    auto &r = s.regs;
    r = {{0x60000,(3249u<<16)|2879},{0x6000c,(2047u<<16)|1919},{0x70008,0xc0000000},
         {0x60400,0x8a100006},{0x60410,0x41},{0x70030,0x01000020},{0x70180,0x84000008},
         {0x7019c,0x100000},{0x701ac,0x100000},{0x70040,~0u}};
    Panel p(s.io());
    auto arm = [&] { return p.arm(0x200000,11520,false,798720); };
    for (auto reg : {0x60800,0x60900,0x43208,0x44408,0x70030,0x60400,0x60410,0x70008}) {
        auto old = r[reg];
        r[reg] = 0x80000000;
        assert(!arm());
        r[reg] = old;
    }
    assert(!p.arm(1,11520,false,798720) && !p.arm(4096,11521,false,798720));
    assert(!p.arm(4096,11520,false,360000) && s.writes.empty());
    assert(arm() && !arm() && s.writes.back() == 0x7019c);
    assert(r[0x70180] == 0x82101408 && r[0x70188] == 90 && r[0x70190] == ((1919u<<16)|2879));
    using R = Panel::Result;
    assert(p.vblank(false) == R::Pending);
    ++r[0x70040];
    assert(p.vblank(false) == R::Pending);
    r[0x701ac] = 0x200000;
    assert(p.vblank(false) == R::Latched && p.vblank(false) == R::Idle);
    r[0x7026c]=1u<<19;
    assert(!p.arm(0x300000,32768,true,798720));
    r[0x7026c]=0;
    r[0x70188]|=0x3a740000;
    assert(p.arm(0x300000,32768,true,798720) && r[0x70188] == 128);
    assert(p.vblank(true) == R::Restoring && r[0x7019c] == 0x200000 && r[0x70188] == 90);
    ++r[0x70040];
    assert(p.vblank(false) == R::Restored);
    assert(p.arm(0x300000,11520,false,798720));
    r[0x44408] = 1u<<31;
    assert(p.vblank(false) == R::Restoring && p.vblank(true) == R::Fault && !arm());
}

int main(int argc, char **argv) {
    wake();
    firmware();
    flips();
    puts("Hardware: 3 suites (Forcewake, firmware/WOPCM/DMA, Pipe A flips) passed");
    if (argc == 3) {
        Firmware f[2];
        for (unsigned i = 0; i < 2; ++i) {
            std::ifstream in(argv[i+1],std::ios::binary);
            std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),{});
            assert(parseFirmware(data.data(),data.size(),i,f[i]));
            printf("CSS version=%x offset=%u upload=%u RSA=%u\n",f[i].version,f[i].offset,f[i].upload,f[i].rsa);
        }
        Partition p;
        assert(partition(f[0].upload,f[1].upload,0,0,p));
        printf("WOPCM base=%#x size=%#x\n",p.base,p.size);
    }
}
