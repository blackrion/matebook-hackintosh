// SPDX-License-Identifier: MIT
#include "../XeFramebuffer/hw/AuxBacklight.hpp"
#include "../XeFramebuffer/core/EdidAndPower.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
using A = xe::AuxBacklight;
static unsigned ticks;
struct Sim {
    uint32_t ctl = 0, words[5] = {};
    uint8_t edid[256] = {};
    unsigned ramp[5] = {}, steps = 0;
    uint8_t dp[2048] = {}, offset = 0;
    unsigned stops = 0, defer = 0, reply = 0, calls = 0, phase = 0, cr = 0, eq = 0;
    bool stuck = false, timeout = false, shortRead = false, fail = false;
    static uint32_t load(void *p, uint32_t reg) {
        auto &s = *static_cast<Sim *>(p);
        assert(reg >= 0x64010 && reg <= 0x64024 && !(reg & 3));
        return reg == 0x64010 ? s.ctl : s.words[(reg - 0x64014) / 4];
    }
    static void store(void *p, uint32_t reg, uint32_t value) {
        auto &s = *static_cast<Sim *>(p);
        assert(reg >= 0x64010 && reg <= 0x64024 && !(reg & 3));
        if (reg != 0x64010) {
            s.words[(reg - 0x64014) / 4] = value;
            return;
        }
        s.ctl = value & ~0x52000000u;
        if (!(value >> 31)) return;
        assert((value & 0xde0803ff) == 0xde08023f);
        ++s.calls;
        if (s.stuck) return;
        s.ctl = 1 << 19;
        if (s.timeout) {
            s.ctl |= 1 << 28;
            return;
        }
        uint8_t tx[20], rx[20] = {};
        for (unsigned i = 0; i < 20; ++i)
            tx[i] = s.words[i / 4] >> (24 - 8 * (i % 4));
        unsigned op = tx[0] >> 4, a = ((tx[0] & 15) << 16) | (tx[1] << 8) | tx[2], n = tx[3] + 1;
        if (op == 1) {
            assert(a == 80 && ((value >> 20) & 31) == 3);
            ++s.stops;
        } else assert(n <= 16 && ((value >> 20) & 31) == 4 + ((op & 1) ? 0 : n));
        unsigned count = 1;
        if (s.defer) {
            --s.defer;
            rx[0] = op < 8 ? 0x80 : 0x20;
        } else if (s.reply)
            rx[0] = s.reply;
        else if (op == 4) {
            assert(a == 80 && n == 1);
            s.offset = tx[4];
        } else if (op == 5) {
            assert(a == 80 && n == 16);
            for (unsigned j = 0; j < n; ++j)
                rx[count++] = s.edid[s.offset++];
        } else if (op != 1) {
            assert(a + n <= sizeof(s.dp));
            if (op == 8) {
                memcpy(s.dp + a, tx + 4, n);
                if (a == 0x722 && s.steps < 5) s.ramp[s.steps++] = 256u * tx[4] + tx[5];
            } else {
                assert(op == 9);
                if (a == 0x202 && s.phase) {
                    bool ready = s.phase == 1 ? ++s.cr > 1 : ++s.eq > 1;
                    unsigned mask = s.phase == 1 ? (ready ? 1 : 0) : (ready ? 7 : 1);
                    s.dp[a] = s.dp[a + 1] = s.fail ? 0 : mask * 17;
                    s.dp[a + 2] = mask == 7;
                    s.dp[a + 4] = 0x51;
                }
                if (!s.shortRead) {
                    memcpy(rx + 1, s.dp + a, n);
                    count += n;
                }
            }
        }
        for (unsigned i = 0; i < 5; ++i) {
            s.words[i] = 0;
            for (unsigned j = 0; j < 4; ++j)
                s.words[i] = s.words[i] * 256 + rx[4 * i + j];
        }
        s.ctl |= (1u << 30) | (count << 20);
    }
    static bool phy(void *p, unsigned pattern, const uint8_t *levels, unsigned n) {
        auto &s = *static_cast<Sim *>(p);
        assert(n == 4 && (pattern == 1 || pattern == 7 || !pattern));
        if (pattern == 7) assert(s.cr == 2 && levels[0] == 1 && levels[1] == 9);
        s.phase = pattern;
        return true;
    }
};
int main(int argc, char **argv) {
    Sim s;
    for (unsigned i=0; i<256; ++i) s.edid[i]=uint8_t(i);
    A a({&s, Sim::load, Sim::store, [](unsigned us) { ticks += (us == 1000); }});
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
    assert(a.check(4) == A::Training && a.retrain(4, Sim::phy, &s) == A::Ok && s.eq == 2);
    assert(!s.phase && !d[0x102] && a.check(4) == A::Ok);
    s.fail = true;
    assert(a.retrain(4, Sim::phy, &s) == A::Training && !s.phase && !d[0x102]);
    s.stuck = true;
    assert(a.read(0, b, 1) == A::Timeout && a.read(0, b, 1) == A::Busy);
    puts("AUX A DPCD/EDID timeout DEFER NACK brightness resume CR/EQ passed");
}
