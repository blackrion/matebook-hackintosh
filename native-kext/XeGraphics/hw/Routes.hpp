// SPDX-License-Identifier: MIT
#pragma once
#include "Hardware.hpp"
namespace xe {
// MTL GUC_SG: shared ENGINE1 enable, separate ENGINE1/0 masks.
// Save only the fields we own. Pipe B is touched only while enabled.
class Routes {
    struct Field { uint32_t reg, bits, value, saved; };
    Field fields[12]={{0x190030,0x10001,0x10001,0},
        {0x190048,1u<<16,1u<<16,0},{0x1900a0,1u<<16,0,0},{0x190100,1u<<16,0,0},{0x190090,1u<<16,0,0},
        {0x190038,1u<<31,1u<<31,0},{0x1900e8,0x80008000,0,0},
        {0x4440c,1,1,0},{0x44404,1,0,0},{0x44200,1u<<31,1u<<31,0},
        {0x4441c,1,1,0},{0x44414,1,0,0}};
    unsigned count=0;
    uint32_t previous=0;
    bool armed=false;
    // Keep the last startup read across rollback. A foreign identity or a
    // failed mask readback must stay visible after restoring firmware state.
    uint32_t sample(XeMMIO io,uint32_t reg) {
        last={reg,io.read(reg)};
        return last.value;
    }
    bool drain(XeMMIO io,unsigned n) {
        constexpr uint32_t valid=1u<<31;
        for (unsigned off=0;off<=4;off+=4) {
            auto pending=sample(io,0x190018+off);
            if (pending==~0u) return false;
            while (pending) {
                uint32_t bit=pending&-pending;
                io.write(0x190070+off,bit);
                if (!io.poll(0x190060+off,valid,valid,100)) {
                    sample(io,0x190060+off);
                    return false;
                }
                auto id=sample(io,0x190060+off);
                auto cls=(id>>16)&7, instance=(id>>20)&63;
                // Only RCS0/BCS0/CCS0 user and the two GuC identities belong to us.
                if (id==~0u || !(id&valid) ||
                    !(((cls==0 || cls==3 || cls==5) && !instance && (id&0xffff)==1) ||
                      (cls==4 && (!instance || instance==16) && (id&0xffff)==0x8000))) return false;
                io.write(0x190060+off,valid);
                io.write(0x190018+off,bit);
                pending&=~bit;
            }
            if (sample(io,0x190018+off)) return false;
        }
        for (unsigned r=0x44408;r<=(n==12?0x44418u:0x44408u);r+=16) {
            // Display IIR queues two edges. Never acknowledge unrelated bits.
            for (unsigned i=0;i<2;++i) {
                auto pending=sample(io,r);
                if (pending&~1u) return false;
                if (!pending) break;
                io.write(r,1);
            }
            if (sample(io,r)) return false;
        }
        auto master=sample(io,0x190010);
        if (master&~0x10003u) return false;
        if (master) io.write(0x190010,master);
        if (sample(io,0x190008)&1) io.write(0x190008,1);
        return !sample(io,0x190010) && !sample(io,0x190008);
    }
public:
    struct Readback { uint32_t reg=0, value=0; } last;
    bool enabled() const { return armed; }
    bool prepare(XeMMIO io) {
        if (count) return false;
        auto tile=sample(io,0x190008);
        if (tile==~0u) return false;
        auto conf=sample(io,0x71008);
        if (conf==~0u) return false;
        previous=tile&(1u<<31);
        io.write(0x190008,0);
        if (sample(io,0x190008)>>31) return false;
        auto n=(conf>>30)==3?12u:10u;
        while (count<n) {
            auto &f=fields[count];
            auto v=sample(io,f.reg);
            if (v==~0u && f.value) { restore(io); return false; }
            f.saved=v&f.bits;
            ++count;
            const auto masked=f.bits^f.value;
            io.write(f.reg,(v&~f.bits)|masked);
            if ((sample(io,f.reg)&f.bits)!=masked) { restore(io); return false; }
        }
        if (!drain(io,n)) { restore(io); return false; }
        return true;
    }
    bool enable(XeMMIO io) {
        if (armed || (!count && !prepare(io))) return false;
        for (unsigned i=0;i<count;++i) {
            auto &f=fields[i];
            auto v=sample(io,f.reg);
            if (v==~0u && f.value) { restore(io); return false; }
            io.write(f.reg,(v&~f.bits)|f.value);
            if ((sample(io,f.reg)&f.bits)!=f.value) { restore(io); return false; }
        }
        io.write(0x190008,1u<<31);
        auto t=sample(io,0x190008);
        if (t==~0u || !(t>>31)) { restore(io); return false; }
        armed=true;
        return true;
    }
    void restore(XeMMIO io) {
        armed=false;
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
