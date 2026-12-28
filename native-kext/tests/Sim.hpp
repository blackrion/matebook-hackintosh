// SPDX-License-Identifier: MIT
#pragma once
#include "../XeGraphics/hw/Hardware.hpp"
#include <unordered_map>
#include <vector>
struct Sim {
    std::unordered_map<uint32_t,uint32_t> regs;
    std::vector<uint32_t> writes;
    uint32_t lut[1024]{};
    unsigned cursor=0, corrupt=~0u;
    unsigned stuck = 0;
    static uint32_t read(void *ctx, uint32_t r) { auto &s=*static_cast<Sim *>(ctx);
        if (r==0x4a404) {
            auto v=s.lut[s.cursor&1023];
            if (s.corrupt==s.cursor) { s.corrupt=~0u; return v^1; }
            return v;
        }
        return s.regs[r]; }
    static void write(void *ctx, uint32_t r, uint32_t v) {
        auto &s = *static_cast<Sim *>(ctx);
        s.writes.push_back(r);
        if (r==0x4a400) s.cursor=v&1023;
        if (r==0x4a404) s.lut[s.cursor++&1023]=v;
        // Tile enable is R/W, pending tile and leaf identities are W1C.
        if (r == 0x190008) {
            s.regs[r] = (s.regs[r] & ~v & 0x7fffffff) | (v & 0x80000000);
            return;
        }
        if (r == 0x190010 || r == 0x190018 || r == 0x19001c ||
            r == 0x190060 || r == 0x190064 || r == 0x44408 || r == 0x44418 || r == 0x44478) {
            s.regs[r] &= ~v;
            return;
        }
        s.regs[r] = v;
        if (r == s.stuck) return;
        if (r == 0xa188) s.regs[0xdfc] = v&1;
        if (r == 0xa278) s.regs[0xd84] = v&1;
        if (r == 0x38a188) s.regs[0x380dfc] = v&1;
        if (r == 0xc314 && (v&1)) { s.regs[r] = 0; s.regs[0xc000] = 0xf000; }
    }
    xe::XeMMIO io() { return {this,read,write,[](unsigned){}}; }
};
