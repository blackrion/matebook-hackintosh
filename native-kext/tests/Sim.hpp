// SPDX-License-Identifier: MIT
#pragma once
#include "../XeGraphics/hw/Hardware.hpp"
#include <unordered_map>
#include <vector>
struct Sim {
    std::unordered_map<uint32_t,uint32_t> regs;
    std::vector<uint32_t> writes;
    unsigned stuck = 0;
    static uint32_t read(void *ctx, uint32_t r) { return static_cast<Sim *>(ctx)->regs[r]; }
    static void write(void *ctx, uint32_t r, uint32_t v) {
        auto &s = *static_cast<Sim *>(ctx);
        s.writes.push_back(r);
        s.regs[r] = v;
        if (r == s.stuck) return;
        if (r == 0xa188) s.regs[0xdfc] = v&1;
        if (r == 0xa278) s.regs[0xd84] = v&1;
        if (r == 0x38a188) s.regs[0x380dfc] = v&1;
        if (r == 0xc314 && (v&1)) { s.regs[r] = 0; s.regs[0xc000] = 0xf000; }
    }
    xe::XeMMIO io() { return {this,read,write,[](unsigned){}}; }
};
