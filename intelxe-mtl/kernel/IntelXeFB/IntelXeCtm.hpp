#pragma once
#include <stdint.h>

namespace xectm {
// Tahoe 25G342 x86_64 IOAcceleratorFamily2 0x4f112/0x4f160: sret 48/24.
// AppleIntelICLLPGraphicsFramebuffer PerformCscTransaction 0x265d2..0x2696c
// consumes three binary32 rows, offsets at byte 12/28/44. Legacy setter
// clears the extended args. Never approximate offsets or extended transforms.
struct Matrix { uint32_t value[12]; };
struct Args { uint32_t value[6]; };
struct Request { uint32_t version, active, coeff[6]; };
static_assert(sizeof(Matrix)==48 && sizeof(Args)==24 && sizeof(Request)==32, "CTM v1 ABI");

// Called under the display lock after validating the request. Version 1
// with active == 0 is an explicit reset, including during wake.
inline bool defer(Request &target, const Request &r, bool suspended, bool restoring) {
    if (!suspended && !restoring) return false;
    target = r;
    return true;
}
inline uint32_t mode(uint32_t saved, const Request &target) {
    return saved | (target.active << 31);
}

// i915 ilk_csc_convert_ctm / ILK_CSC_COEFF_FP. Round once to the nearest
// nine-bit mantissa, keep the low three bits clear, saturate before packing.
inline uint32_t encode(uint32_t bits) {
    const unsigned e = (bits >> 23) & 255;
    if (e < 114) return 0;
    const unsigned sign = (bits >> 16) & 0x8000;
    if (e >= 129) return sign | 0x6ff8;
    const unsigned exp = e < 124 ? 3 : (126u - e) & 7;
    const unsigned shift = e < 124 ? 138 - e : 15;
    const unsigned mant = ((0x800000u | (bits & 0x7fffffu)) + (1u << (shift-1))) >> shift;
    return sign | (exp << 12) | ((mant > 511 ? 511 : mant) << 3);
}
inline bool convert(const Matrix &m, const Args &args, Request &out) {
    for (auto v : args.value) if (v) return false;
    Request r = {1, 0, {}};
    bool nonzero = false;
    for (unsigned i=0; i<3; ++i) {
        if (m.value[4*i+3] & 0x7fffffff) return false;
        for (unsigned j=0; j<3; ++j) {
            const auto bits = m.value[4*i+j];
            if ((bits & 0x7f800000) == 0x7f800000) return false;
            const auto c = encode(bits);
            nonzero |= c != 0;
            r.active |= c != (i == j ? 0x7800u : 0u);
            r.coeff[2*i+j/2] |= c << (j & 1 ? 0 : 16);
        }
    }
    if (!nonzero) return false;
    out = r;
    return true;
}
// Only an enabled RGB 8-bpc pipe with a matching MSA and no DSC. Preserve
// all unrelated GOP bits, including any existing dither policy.
inline uint32_t spatial(uint32_t misc, uint32_t ddi, uint32_t msa, uint32_t dss) {
    if ((ddi & 0x80700000u) != 0x80000000u || (msa & 0xee) != 0x20 ||
        (dss & 0x80008000u) || (misc & 0xf0)) return misc;
    return (misc & ~0xcu) | 0x10;
}
}
