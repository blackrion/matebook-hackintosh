// SPDX-License-Identifier: MIT
#include "AuxSim.hpp"
#include <initializer_list>
static void slider() {
    AuxSim s;
    auto d=s.dp;
    A aux({&s,AuxSim::load,AuxSim::store,[](unsigned){}});
    unsigned value=1025;
    assert(aux.slider(value,true)==A::Invalid && !s.calls && aux.brightness(50,1001)==A::Invalid);
    // Both capabilities present. An inactive HDR path wins and probe is read-only.
    d[0x340]=1; d[0x341]=16; d[0x342]=1; d[0x344]=0x41;
    d[0x701]=1; d[0x702]=2; d[0x721]=0x44; d[0x722]=123;
    assert(aux.slider(value,false)==A::Ok && value==1024 && !s.steps && d[0x344]==0x41);
    value=768;
    for (unsigned step=1;step<=3;++step) {
        s.nackAt=s.calls+step;
        assert(aux.slider(value,true)==A::Nack && !s.steps);
        assert(d[0x344]==0x41 && !d[0x354] && d[0x721]==0x44 && d[0x722]==123);
    }
    s.corruptAt=s.calls+6; // mode readback after level + mode writes
    assert(aux.slider(value,true)==A::Protocol && d[0x344]==0x41 && !d[0x354] && !d[0x355]);
    s.steps=0;
    assert(aux.slider(value,true)==A::Ok && d[0x344]==0x51 && d[0x354]==44 && d[0x355]==1);
    assert(s.steps==5 && s.ramp[0]==380 && s.ramp[4]==300 && d[0x721]==0x44 && d[0x722]==123);
    assert(aux.slider(value,false)==A::Ok && value==768);
    value=0;
    s.corruptAt=s.calls+7;
    assert(aux.slider(value,true)==A::Protocol && d[0x354]==44 && d[0x355]==1);
    assert(aux.slider(value,true)==A::Ok && d[0x354]==1 && !d[0x355]);
    d[0x340]=255; // fall back to VESA narrow, retain upper mode bits
    value=512;
    s.nackAt=s.calls+8;
    assert(aux.slider(value,true)==A::Nack && d[0x721]==0x44 && d[0x722]==123);
    assert(aux.slider(value,true)==A::Ok && d[0x721]==0x46 && d[0x722]==128);
    assert(aux.slider(value,false)==A::Ok && value==514);
    d[0x702]=6;
    for (auto bits : {0,17,31}) {
        d[0x724]=bits;
        assert(aux.slider(value,false)==A::Invalid);
    }
    d[0x724]=12; d[0x722]=16;
    assert(aux.slider(value,false)==A::Protocol);
}
static unsigned ticks;
int main(int argc, char **argv) {
    slider();
    AuxSim s;
    for (unsigned i=0; i<256; ++i) s.edid[i]=uint8_t(i);
    A a({&s, AuxSim::load, AuxSim::store, [](unsigned us) { ticks += (us == 1000); }});
    uint8_t b[128] = {};
    assert(a.resume() == A::Invalid && a.read(0, b, 17) == A::Invalid);
    s.defer = 2;
    assert(a.edid(b, 1) == A::Ok && s.calls == 12 && s.stops == 1);
    for (unsigned i = 0; i < 128; ++i)
        assert(b[i] == 128 + i);
    assert(a.write(32, b, 16) == A::Ok && !memcmp(s.dp + 32, b, 16));
    s.defer = 8;
    assert(a.read(0, b, 1) == A::Deferred);
    s.reply = 16;
    assert(a.read(0, b, 1) == A::Nack);
    s.reply = 64;
    assert(a.edid(b) == A::Nack && s.stops == 2);
    s.reply = 0;
    if (argc==2) {
        FILE *file=fopen(argv[1],"rb");
        assert(file && fread(s.edid,1,256,file)==256 && fgetc(file)==EOF);
        fclose(file);
        uint8_t panel[256];
        assert(a.edid(panel)==A::Ok && a.edid(panel+128,1)==A::Ok);
        xe::PanelEDID mode;
        assert(!memcmp(panel,s.edid,256) && mode.parse(panel,256) && mode.clockKHz==798720);
        puts("EDO142 over simulated I2C MOT/STOP: 256/256, 798720 kHz");
    }
    s.shortRead = true;
    assert(a.read(0, b, 1) == A::Protocol);
    s.shortRead = false;
    s.timeout = true;
    assert(a.read(0, b, 1) == A::Timeout);
    s.timeout = false;
    assert(a.brightness(50, 0) == A::Invalid);
    auto d = s.dp;
    d[0x701] = 1;
    d[0x702] = 6;
    d[0x724] = 12;
    d[0x720] = 0xa1;
    d[0x721] = 0x44;
    assert(a.brightness(110, 5) == A::Ok && ticks == 5 && d[0x722] == 15 && d[0x723] == 255);
    assert(s.steps==5);
    for (unsigned i=0;i<5;i++) assert(s.ramp[i]==819*(i+1));
    assert(d[0x720] == 0xa1 && d[0x721] == 0x46 && !(s.ctl & (1 << 19)));
    assert(a.brightness(-10, 0) == A::Ok && !d[0x722] && !d[0x723]);
    assert(a.brightness(50, 0) == A::Ok && d[0x722] == 8 && !d[0x723]);
    d[0x722] = d[0x721] = 0;
    assert(a.resume() == A::Ok && d[0x722] == 8 && d[0x721] == 2);
    d[0x702] = 2;
    d[0x723] = 11;
    assert(a.brightness(100, 0) == A::Ok && d[0x722] == 255 && d[0x723] == 11);
    d[2] = 4;
    d[3] = 128;
    assert(a.check(4) == A::Training && a.retrain(4, AuxSim::phy, &s) == A::Ok && s.eq == 2);
    assert(!s.phase && !d[0x102] && a.check(4) == A::Ok);
    s.fail = true;
    assert(a.retrain(4, AuxSim::phy, &s) == A::Training && !s.phase && !d[0x102]);
    s.stuck = true;
    assert(a.read(0, b, 1) == A::Timeout && a.read(0, b, 1) == A::Busy);
    puts("AUX A DPCD/EDID timeout DEFER NACK brightness resume CR/EQ passed");
}
