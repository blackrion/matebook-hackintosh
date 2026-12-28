// SPDX-License-Identifier: MIT
#pragma once
#include "../XeFramebuffer/hw/AuxBacklight.hpp"
#include "../XeFramebuffer/core/EdidAndPower.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
using A = xe::AuxBacklight;
struct AuxSim {
    uint32_t ctl = 0, words[5] = {};
    uint8_t edid[256] = {};
    unsigned ramp[5] = {}, steps = 0;
    uint8_t dp[2048] = {}, offset = 0;
    unsigned corruptAt = 0, nackAt = 0, stops = 0, defer = 0, reply = 0, calls = 0, phase = 0, cr = 0, eq = 0;
    bool stuck = false, timeout = false, shortRead = false, fail = false;
    static uint32_t load(void *p, uint32_t reg) {
        auto &s = *static_cast<AuxSim *>(p);
        assert(reg >= 0x64010 && reg <= 0x64024 && !(reg & 3));
        return reg == 0x64010 ? s.ctl : s.words[(reg - 0x64014) / 4];
    }
    static void store(void *p, uint32_t reg, uint32_t value) {
        auto &s = *static_cast<AuxSim *>(p);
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
        if (s.calls==s.nackAt) rx[0]=0x10;
        else if (s.defer) {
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
                if (a == 0x722 && s.steps < 5) s.ramp[s.steps++] = n==1 ? tx[4] : 256u * tx[4] + tx[5];
                if (a == 0x354) {
                    assert(n==4 && !tx[6] && !tx[7]);
                    if (s.steps<5) s.ramp[s.steps++]=tx[4]+256u*tx[5];
                }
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
                    if (s.calls==s.corruptAt) rx[1]^=1;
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
        auto &s = *static_cast<AuxSim *>(p);
        assert(n == 4 && (pattern == 1 || pattern == 7 || !pattern));
        if (pattern == 7) assert(s.cr == 2 && levels[0] == 1 && levels[1] == 9);
        s.phase = pattern;
        return true;
    }
};
