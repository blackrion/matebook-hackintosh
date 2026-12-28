// SPDX-License-Identifier: MIT
#pragma once
#include "Hardware.hpp"
namespace xe {
// MTL GUC_SG: shared ENGINE1 enable, separate ENGINE1/0 masks.
// Save only the fields we own. Pipe B is touched only while enabled.
class Routes {
    struct Field { uint32_t reg, bits, value, saved; };
    Field fields[9]={{0x190030,1u<<16,1u<<16,0},{0x190090,1u<<16,0,0},
        {0x190038,1u<<31,1u<<31,0},{0x1900e8,0x80008000,0,0},
        {0x4440c,1,1,0},{0x44404,1,0,0},{0x44200,1u<<31,1u<<31,0},
        {0x4441c,1,1,0},{0x44414,1,0,0}};
    unsigned count=0;
    uint32_t previous=0;
public:
    bool enable(XeMMIO io) {
        if (count) return false;
        auto tile=io.read(0x190008), conf=io.read(0x71008);
        if (tile==~0u) return false;
        previous=tile&(1u<<31);
        io.write(0x190008,0);
        auto n=conf!=~0u && (conf>>30)==3?9u:7u;
        while (count<n) {
            auto &f=fields[count];
            auto v=io.read(f.reg);
            // IMR with all interrupts masked is a valid reset state.
            if (v==~0u && f.value) { restore(io); return false; }
            f.saved=v&f.bits;
            ++count;
            io.write(f.reg,(v&~f.bits)|f.value);
            if ((io.read(f.reg)&f.bits)!=f.value) { restore(io); return false; }
        }
        io.write(0x190008,1u<<31);
        return true;
    }
    void restore(XeMMIO io) {
        io.write(0x190008,0);
        while (count) {
            auto &f=fields[--count];
            auto v=io.read(f.reg);
            if (v!=~0u || !f.value) io.write(f.reg,(v&~f.bits)|f.saved);
        }
        io.write(0x190008,previous);
    }
    void disable(XeMMIO io) { if (count) restore(io); }
};
}
