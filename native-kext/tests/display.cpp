// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/core/EdidAndPower.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cmath>
#include "Sim.hpp"
#include <algorithm>
using namespace xe;

static void color() {
    ColorPipeline p{};
    p.encode(nullptr,nullptr,nullptr,0x10002);
    assert(p.gammaMode==0xc0010001 && p.planeColor==0x2000);
    for (unsigned i=0;i<1024;i++) assert(p.gamma[i]==i*0x100401);
    for (unsigned i=0;i<129;i++) assert(p.degamma[i]==i<<17);
    assert(p.degamma[130]==1u<<24);
    assert(p.matrix[0]==0x78000000 && p.matrix[2]==0x7800 && p.matrix[5]==0x78000000);
    // Linear-light sRGB to Display P3 (D65). Verify each reconstructed component.
    const double p3[]={.822462,.177538,0,.033194,.966806,0,.017083,.072397,.910520};
    int32_t q[9];
    for (unsigned i=0;i<9;i++) q[i]=int32_t(std::round(p3[i]*65536));
    uint16_t lut[3][1024]={};
    uint32_t linear[129]={};
    for (unsigned i=0;i<129;i++) {
        double x=i/128.;
        linear[i]=uint32_t(std::round((x<=.04045?x/12.92:std::pow((x+.055)/1.055,2.4))*16777216));
    }
    for (unsigned i=0;i<1024;i++) {
        double x=i/1023.;
        for (auto &channel:lut)
            channel[i]=uint16_t(std::round((x<=.0031308?12.92*x:1.055*std::pow(x,1/2.4)-.055)*65535));
    }
    p.encode(lut,linear,q,0);
    assert((p.gamma[512]&1023)==753 && p.degamma[64]==linear[64]);
    for (unsigned i=0;i<9;i++) {
        unsigned v=(p.matrix[2*(i/3)+(i%3==2)]>>(i%3==1?0:16))&65535;
        double decoded=((v>>3)&511)/double(512u<<(v>>12));
        assert(std::abs(decoded-p3[i])<1./1024);
    }
    Sim hw;
    assert(!p.restore(hw.io(),0) && hw.writes.empty());
    hw.regs={{0x70030,0x20},{0x60400,0x8a100006},{0x60410,0x41}};
    assert(p.restore(hw.io(),0x40));
    assert(hw.regs[0x49028]==0x80000040 && hw.regs[0x49010]==p.matrix[0] &&
           hw.regs[0x4a480]==0xc0000001 && hw.regs[0x701cc]==0x2000);
    assert(std::count(hw.writes.begin(),hw.writes.end(),0x4a404)==1024);
    assert(std::count(hw.writes.begin(),hw.writes.end(),0x4a488)==131);
    assert(ColorPipeline::coefficient(-65536)==0xf800 && ColorPipeline::coefficient(131072)==0x6800);
}

static void sum(uint8_t *p,unsigned n) {
    uint8_t s=0;
    for (unsigned i=0;i<n-1;i++) s+=p[i];
    p[n-1]=uint8_t(-s);
}
static void edid(const char *path) {
    uint8_t data[256]={0,255,255,255,255,255,255,0};
    data[18]=1; data[19]=4; data[20]=0xb5; data[126]=1;
    sum(data,128);
    auto b=data+128;
    const uint8_t ext[]={0x70,0x20,23,2,0,0x22,0,20,255,47,12,0x88,
        0x3f,11,0x71,1,155,0,31,0,127,7,127,0,23,0,5,0};
    memcpy(b,ext,sizeof(ext)); sum(b+1,28); sum(b,128);
    PanelEDID mode;
    assert(mode.parse(data,256) && mode.clockKHz==798720);
    for (unsigned n=0;n<256;n++) assert(!mode.parse(data,n));
    for (unsigned i=0;i<256;i++) {
        data[i]^=1; assert(!mode.parse(data,256) && !mode.clockKHz); data[i]^=1;
    }
    b[12]--; sum(b,128); assert(!mode.parse(data,256));
    sum(b+1,28); sum(b,128); assert(!mode.parse(data,256));
    b[12]++; b[7]=21; sum(b+1,28); sum(b,128); assert(!mode.parse(data,256));
    b[7]=20; sum(b+1,28); sum(b,128);
    data[20]=0xa5; sum(data,128); assert(!mode.parse(data,256));
    if (path) {
        FILE *file=fopen(path,"rb");
        assert(file && fread(data,1,256,file)==256 && fgetc(file)==EOF);
        fclose(file);
        assert(mode.parse(data,256));
        printf("EDO142 EDID 1.4 + DisplayID: %u kHz, RGB10\n",mode.clockKHz);
    }
}
using P=DisplayPower;
struct Link {
    bool dark=false, trained=true, restored=false, stale=false;
    uint64_t generation=1;
    unsigned events=0;
    P::Link ops() {
        return {this,[](void *p,P::Step s,PowerImage &image) {
            auto &f=*static_cast<Link *>(p);
            ++f.events;
            switch (s) {
                case P::Save: image.generation=f.generation; image.color.encode(nullptr,nullptr,nullptr,0); break;
                case P::ExitPSR: assert(!f.dark); break;
                case P::StopFlips: assert(!f.dark); break;
                case P::Dark: f.dark=true; f.restored=false; break;
                case P::Down: assert(f.dark); f.trained=false; break;
                case P::Train: assert(f.dark); f.trained=true; break;
                case P::Restore:
                    assert(f.dark && f.trained && image.mode.valid() && image.color.gamma[1023]==0x3fffffff);
                    f.restored=true; break;
                case P::FreshLatch:
                    assert(f.restored && f.dark);
                    if (!f.stale) image.generation=++f.generation;
                    break;
                case P::Light: assert(!f.stale && f.restored && f.trained); f.dark=false; break;
            }
            return true;
        }};
    }
};
static void colorTransaction() {
    struct Fixture { Sim hw; DisplayPower power; } f;
    auto &hw=f.hw;
    auto &power=f.power;
    hw.regs={{0x70030,0x20},{0x60400,0x8a100006},{0x60410,0x41}};
    P::Link link{&f,[](void *ctx,P::Step step,PowerImage &image) {
        auto &x=*static_cast<Fixture *>(ctx);
        if (step==P::Save) { image.generation=1; image.color.encode(nullptr,nullptr,nullptr,0); }
        if (step==P::Restore) return x.power.restore(x.hw.io());
        if (step==P::FreshLatch) ++image.generation;
        return true;
    }};
    int32_t q[]={32768,-16384,0,0,65536,0,0,0,65536};
    uint16_t rgb[3][1024]{};
    for (unsigned i=0;i<1024;i++) rgb[0][i]=uint16_t(i);
    assert(!power.updateCTM(q,9) && power.setPowerState(P::Blank,link));
    assert(power.updateCTM(q,9) && power.updateGamma(rgb,1024,10));
    q[0]=0; q[8]=INT32_MIN;
    rgb[0][100]=42; rgb[2][1023]=1024;
    assert(!power.updateCTM(q,9) && !power.updateCTM(q,8));
    assert(!power.updateGamma(rgb,1024,10) && !power.updateGamma(rgb,1023,10) &&
           !power.updateGamma(rgb,1024,12) && hw.writes.empty());
    assert(power.setPowerState(P::Sleep,link));
    hw.corrupt=100;
    assert(!power.setPowerState(P::On,link) && !power.running());
    assert(power.failures==1 && power.rollbacks==1 && !power.commits);
    assert(hw.lut[100]==100*0x100401 && hw.regs[0x49010]==0x78000000);
    assert(power.setPowerState(P::On,link) && power.running() && power.commits==1);
    assert(hw.lut[100]==100u<<20 && hw.regs[0x49010]==
           ((uint32_t(ColorPipeline::coefficient(32768))<<16)|ColorPipeline::coefficient(-16384)));
    puts("CTM + RGB10 staged, malformed tables rejected, sleep reload, readback rollback and retry passed");
}
int main(int argc,char **argv) {
    colorTransaction();
    color();
    edid(argc>1?argv[1]:nullptr);
    Link f;
    P power;
    unsigned attempts=0;
    P::Link missing{&attempts,[](void *ctx,P::Step step,PowerImage &) {
        assert(step==P::Save);
        ++*static_cast<unsigned *>(ctx);
        return false;
    }};
    assert(power.setPowerState(P::On,missing) && !attempts);
    assert(!power.setPowerState(P::Sleep,missing) && attempts==1 && power.running());
    assert(power.setPowerState(P::On,missing) && attempts==1);
    assert(!power.setPowerState(3,f.ops()));
    for (unsigned i=0;i<50;i++) {
        assert(power.setPowerState(P::Blank,f.ops()) && f.dark && !power.running());
        assert(power.setPowerState(P::Sleep,f.ops()) && !f.trained);
        f.stale=true;
        assert(!power.setPowerState(P::On,f.ops()) && f.dark && !power.running());
        f.stale=false;
        assert(power.setPowerState(P::On,f.ops()) && power.running() && !f.dark);
        assert(f.generation==i+2 && f.events==12*(i+1));
    }
    puts("RGB10 identity/sRGB/P3, EDID bounds/checksums, 50 blank/sleep/wake cycles, 50 stale frames rejected");
}
