// SPDX-License-Identifier: MIT
#pragma once
#include "Profiles.hpp"
namespace xe::sealed {
#include "../../build/sealed.inc"
constexpr const unsigned char *linked[]={image2,image3,image4,image5};

// Called on the private destination after copying, never on a client mapping.
// A shared zero state page may match several PSOs. Intersect their masks with
// the ISA and packet so different reviewed programs cannot be spliced together.
struct Proof {
    profile::Program kind=profile::Data;
    unsigned mask=0;
};
inline bool reserved(uint64_t va) {
    return va==profile::code || va==0xfe3000 || va==0xfe5000;
}
inline Proof verify(uint64_t va,const void *copy,unsigned bytes) {
    if (!copy || !reserved(va)) return {};
    if (va==profile::code && bytes==sizeof(image0) && !__builtin_memcmp(copy,image0,bytes))
        return {profile::VecAdd,1};
    if (va==profile::code && bytes==sizeof(image1) && !__builtin_memcmp(copy,image1,bytes))
        return {profile::Triangle,2};
    bool code=va==profile::code;
    if (bytes!=(code ? 8192u:4096u)) return {};
    unsigned mask=0;
    for (unsigned i=0;i<4;++i)
        if (!__builtin_memcmp(copy,linked[i]+(code ? 4096:va==0xfe3000 ? 12288:16384),bytes))
            mask|=4u<<i;
    if (!mask) return {};
    return {code ? (mask==4 ? profile::ComputeISA:profile::RenderISA):profile::State,mask};
}
inline bool matches(unsigned mask,const XeInlineBatch &packet) {
    if (!mask || packet.bytes<20 || packet.bytes>sizeof(packet) || packet.bytes%4) return false;
    unsigned n=packet.bytes-16;
    if (mask==1 || mask==2) return packet.engine==(mask==1 ? XeMICompute:XeMIRender);
    for (unsigned i=0;i<4;++i)
        if ((mask&(4u<<i)) && packet.engine==(i ? XeMIRender:XeMICompute) &&
            !__builtin_memcmp(packet.words,linked[i],n)) return true;
    return false;
}
}
