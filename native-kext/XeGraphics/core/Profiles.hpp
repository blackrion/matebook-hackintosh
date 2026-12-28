// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeMTLDriver/Segment.h"

namespace xe {
// Reviewed gen125 profiles from tests/encode_batches.c, one packet per line.
// Match all fields, including reserved bits, padding, lengths and ordering.
// Rebuilding the driver never regenerates or widens the admission policy.
namespace profile {
constexpr uint32_t triangle[]={
    0x7a000004,0x101021,0,0,0,0,
    0x69040300,
    0x61010014,0x21,0,0x10a0000,0xfe3021,0,0xfe3021,0,0x21,0,0xfe1021,0,0xfffff001,0x1001,0x1001,0x2001,0x20,0,0,0x20,0,0,
    0x7a000004,0x100c04,0,0,0,0,
    0x79190002,0xfe3002,0,0x1000,
    0x78770001,0,0,
    0x787c0001,0,0,
    0x79120000,8,
    0x79130000,0x80008,
    0x79140000,0x100008,
    0x79150000,0x180008,
    0x786d1f00,2,
    0x78580001,0x801000,0xef80ef8,
    0x78590001,0x801000,0,
    0x785a0001,0x801000,0,
    0x785b0001,0x801000,0,
    0x787f0001,0,0,
    0x78800001,0,0,
    0x78210000,0x100,
    0x78230000,0x140,
    0x78240000,0x181,
    0x782a0000,0x40,
    0x79000002,0,0xff00ff,0,
    0x791c0007,0,0,0,0,0,0,0xae2ae662,0x880000,
    0x780d0000,0,
    0x78180000,1,
    0x78050008,0xe1000000,0,0,0,2,0xc0000000,0,0,0,
    0x78060006,0,0,0,0,2,0,0,
    0x78070003,0x4000000,0,0,0,
    0x784e0002,0,0,0,
    0x78520004,0,0,0,0,0,
    0x780c0000,0,
    0x784b0000,4,
    0x78090001,0x2870000,0x22220000,
    0x78490001,0,0,
    0x784a0000,0xc000,
    0x78560001,0,0,
    0x78100007,0,0,0,0,0,0x200800,0x88400005,0,
    0x781b0007,0,0,0,0,0,0,0,0,
    0x781c0003,0,0,0,0,
    0x781d0009,0,0,0,0,0,0,0,0,0,0,
    0x78110008,0,0,0,0,0,0,0,0,0,
    0x781e0003,0,0,0,0,
    0x78120002,0,0xd0000000,0x100200,
    0x78130002,0x80002,0,8,
    0x78500003,0x4810001,0,0,0,
    0x781f0004,0x30000820,0,0,0xf,0,
    0x78140000,0x2100000,
    0x7820000a,0x10c0,0,0x40000,0,0,0x1f800002,0x60000,0,0,0,0,
    0x784f0000,0x81800000,
    0x784d0000,0x4398e600,
    0x7b000005,4,3,0,1,0,0,
    0x7a000004,0x10105020,0xfe4008,0,0x3456789a,0xc0ffee12,
};
constexpr uint32_t vector[]={
    0x69040302,
    0x61010014,0x21,0,0x10a0000,0x21,0,0x21,0,0x21,0,0xfe1021,0,0xfffff001,0xfffff001,0xfffff001,0x1001,0x21,0,0,0x21,0,0,
    0x72000004,0,0,0x708008,0,0,
    0x72080025,0,0,0,0x66020000,0xffff,0x1f,0x80,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,2,0,0,0xad,0xfe4008,0,0x3456789a,0xc0ffee12,0x1100000,0,0x2100000,0,0x3100000,0,0,0,
};
constexpr uint32_t copy[]={
    0x50500014,0x824000ff,0,0x1000100,0x2100000,0,0x80000000,0,0x24003ff,0x1100000,0,0x80000000,0,0,0,0,0x203fc0ff,0,0xb,0x203fc0ff,0,0xb,
    0x13004003,0xfe4008,0,0x3456789a,0xc0ffee12,
};
enum Program : unsigned { Data, Triangle, VecAdd, RenderISA, ComputeISA, State };
#include "Reflected.hpp"
template<unsigned N,class Reloc>
bool matches(const uint32_t *words,unsigned length,const uint32_t (&expected)[N],Reloc reloc) {
    if (length!=N) return false;
    for (unsigned i=0;i<N;) {
        const unsigned n=(expected[i]>>16)==0x6904 ? 1:2+(expected[i]&255);
        if (n>N-i || words[i]!=expected[i]) return false;
        for (unsigned j=1;j<n;++j)
            if (!reloc(i+j) && words[i+j]!=expected[i+j]) return false;
        i+=n;
    }
    return true;
}

// NM_TWO_LAYERS. The sealed triangle binding table points at a 256² BGRA8
// target. Only the walker inline buffers and BLT bases are relocatable.
template<class Resolve>
bool scan(const XeInlineBatch &packet,unsigned length,Resolve resolve) {
    constexpr uint64_t isa=0xfe1000, sync=0xfe4008, rt=0x1100000;
    constexpr unsigned plane=256*256*4, vectorBytes=128*32*4;
    auto w=packet.words;
    auto va=[&](unsigned i) { return uint64_t(w[i]) | (uint64_t(w[i+1])<<32); };
    if (packet.engine==XeMICopy) {
        if (length!=sizeof(copy)/4) return false;
        unsigned rows=w[3]>>16;
        if (!rows || rows>256 || (w[3]&65535)!=256 ||
            w[16]!=0x203fc000+rows-1 || w[19]!=w[16]) return false;
        for (unsigned i=1;i<=8;i+=7)
            if (w[i]!=0x824000ff && w[i]!=0x24003ff) return false;
        if (!matches(w,length,copy,[](unsigned i){
            return i==1 || (i>=3 && i<=5) || (i>=8 && i<=10) || i==16 || i==19;
        })) return false;
        auto src=va(9),dst=va(4);
        return !(src&(w[8]>>31 ? 0xfffff:4095)) && !(dst&(w[1]>>31 ? 0xfffff:4095)) &&
               (src>dst ? src-dst:dst-src)>=plane &&
               resolve(src,plane,false,Data) && resolve(dst,plane,true,Data) &&
               resolve(sync,8,true,Data);
    }
    if (length!=sizeof(triangle)/4 && length!=sizeof(vector)/4) {
        bool compute=w[0]==0x69040302;
        return (compute || packet.engine==XeMIRender) && reflected({w,length},compute,resolve);
    }
    if (packet.engine==XeMIRender && matches(w,length,triangle,[](unsigned){ return false; }))
        return resolve(isa,3*4096,false,Triangle) && resolve(rt,plane,true,Data) &&
               resolve(sync,8,true,Data);
    if (!matches(w,length,vector,[](unsigned i){ return i>=60 && i<66; })) return false;
    if (!resolve(isa,4096,false,VecAdd) || !resolve(sync,8,true,Data)) return false;
    for (unsigned i=60;i<66;i+=2)
        if ((va(i)&3) || !resolve(va(i),vectorBytes,i==64,Data)) return false;
    return true;
}
}
}
