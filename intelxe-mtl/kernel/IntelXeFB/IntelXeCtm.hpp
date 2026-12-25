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

// Extended CTM request (v2) carrying Display 14.00 13-bit two's-complement
// pre- and post-offsets alongside the 3x3 CSC coefficients.
struct ExtendedRequest {
    uint32_t version, active;
    uint32_t coeff[6];
    uint32_t preoff[3];
    uint32_t postoff[3];
};
static_assert(sizeof(ExtendedRequest) == 56, "CTM v2 ABI");

inline bool defer(ExtendedRequest &target, const ExtendedRequest &r, bool suspended, bool restoring) {
    if (!suspended && !restoring) return false;
    target = r;
    return true;
}
inline uint32_t mode(uint32_t saved, const ExtendedRequest &target) {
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

// Display 14.00 PIPE_CSC_PREOFF / PIPE_CSC_POSTOFF: 13-bit two's-complement
// S0.12 fixed point (scale 4096, range [-1.0, +4095/4096], mask 0x1FFF).
// Rejects NaN, Inf, and offsets with |v| > 1.0f.
inline bool encodeOffset(uint32_t bits, uint32_t &outReg) {
    const unsigned e = (bits >> 23) & 255u;
    const unsigned frac = bits & 0x7fffffu;
    if (e == 255u) return false; // NaN / Inf
    if (e > 127u || (e == 127u && frac != 0u)) return false; // |offset| > 1.0
    if (e < 114u) { // < 0.5 / 4096 (including +/-0.0 and subnormals)
        outReg = 0u;
        return true;
    }
    const unsigned shift = 138u - e; // in [11, 24]
    const unsigned mag = ((0x800000u | frac) + (1u << (shift - 1u))) >> shift;
    if (bits >> 31) {
        const int32_t neg = -(int32_t)(mag > 4096u ? 4096u : mag);
        outReg = (uint32_t)neg & 0x1fffu;
    } else {
        outReg = (mag >= 4096u ? 4095u : mag) & 0x1fffu;
    }
    return true;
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

// Convert a 3x4 macOS CTM (3x3 matrix + post-offsets at m.value[3/7/11]) to
// Display 14.00 CSC coefficients + PIPE_CSC_POSTOFF 13-bit 2's-complement regs.
// Rejects unknown extended args, NaN/Inf, all-zero 3x3, or |offset| > 1.0.
inline bool convertWithOffset(const Matrix &m, const Args &args, ExtendedRequest &out) {
    for (auto v : args.value) if (v) return false;
    ExtendedRequest r = {2, 0, {}, {}, {}};
    bool nonzero = false;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t off = 0;
        if (!encodeOffset(m.value[4 * i + 3], off)) return false;
        r.postoff[i] = off;
        if (off != 0u) r.active = 1u;
        for (unsigned j = 0; j < 3; ++j) {
            const auto bits = m.value[4 * i + j];
            if ((bits & 0x7f800000u) == 0x7f800000u) return false;
            const auto c = encode(bits);
            nonzero |= c != 0u;
            r.active |= c != (i == j ? 0x7800u : 0u);
            r.coeff[2 * i + j / 2] |= c << (j & 1 ? 0 : 16);
        }
    }
    if (!nonzero) return false;
    out = r;
    return true;
}

inline bool toBaseRequest(const ExtendedRequest &ext, Request &out) {
    if (ext.version != 2u || ext.active > 1u) return false;
    for (unsigned i = 0; i < 3; ++i)
        if (ext.preoff[i] || ext.postoff[i]) return false;
    out = {1u, ext.active, {ext.coeff[0], ext.coeff[1], ext.coeff[2], ext.coeff[3], ext.coeff[4], ext.coeff[5]}};
    return true;
}

inline ExtendedRequest fromBaseRequest(const Request &r) {
    return {
        2u,
        r.active ? 1u : 0u,
        {r.coeff[0], r.coeff[1], r.coeff[2], r.coeff[3], r.coeff[4], r.coeff[5]},
        {0u, 0u, 0u},
        {0u, 0u, 0u},
    };
}

inline bool validExtendedRequest(const ExtendedRequest &r) {
    if (r.version != 2u || r.active > 1u) return false;
    for (unsigned i = 0; i < 3; ++i) {
        if (r.preoff[i] > 0x1fffu || r.postoff[i] > 0x1fffu) return false;
    }
    return true;
}

inline bool hasOffsets(const ExtendedRequest &r) {
    for (unsigned i = 0; i < 3; ++i)
        if (r.preoff[i] || r.postoff[i]) return true;
    return false;
}

// Only an enabled RGB 8-bpc pipe with a matching MSA and no DSC. Preserve
// all unrelated GOP bits, including any existing dither policy.
inline uint32_t spatial(uint32_t misc, uint32_t ddi, uint32_t msa, uint32_t dss) {
    if ((ddi & 0x80700000u) != 0x80000000u || (msa & 0xee) != 0x20 ||
        (dss & 0x80008000u) || (misc & 0xf0)) return misc;
    return (misc & ~0xcu) | 0x10;
}

// PIPE_MISC BPC / dithering helpers for native 10-bpc vs 8-bpc dithered links:
//   TRANS_DDI_FUNC_CTL bits 22:20: 0 = 8-bpc, 1 = 10-bpc; bit 31 = enable
//   TRANS_MSA_MISC     bits  7:5 : 1 (0x20) = 8-bpc, 2 (0x40) = 10-bpc; bits 3:1 = 0 (RGB)
//   PIPE_MISC          bits  7:5 : 0 (0x00) = 8-bpc, 1 (0x20) = 10-bpc, 2 (0x40) = 6-bpc,
//                                  4 (0x80) = 12-bpc (PIPE_MISC_BPC_12_ADLP on Display 13/14; 3 is reserved)
//   PIPE_MISC          bit   4   : dithering enable; bits 3:2 = dithering type (0 = spatial)
inline bool isNative10BpcLink(uint32_t ddi, uint32_t msa, uint32_t dss) {
    return (ddi & 0x80700000u) == 0x80100000u && (msa & 0xeeu) == 0x40u && !(dss & 0x80008000u);
}

inline uint32_t pipeMiscBpc(uint32_t misc) {
    switch ((misc >> 5) & 7u) {
    case 0u: return 8u;
    case 1u: return 10u;
    case 2u: return 6u;
    case 4u: return 12u; // PIPE_MISC_BPC_12_ADLP (Display 13/14; 3 is reserved)
    default: return 0u;
    }
}

// Native 10-bpc direct output (no dithering) when DDI+MSA are 10-bpc RGB without DSC;
// falls back to spatial() 8-bpc dithering when DDI+MSA are 8-bpc RGB without DSC;
// otherwise preserves misc unchanged.
inline uint32_t spatial10(uint32_t misc, uint32_t ddi, uint32_t msa, uint32_t dss) {
    if (isNative10BpcLink(ddi, msa, dss))
        return (misc & ~0xfcu) | 0x20u; // BPC_10 (1<<5), dithering disabled (bits 4:2 clear)
    return spatial(misc, ddi, msa, dss);
}

// Plane-aware PIPE_MISC policy:
//   - Native 10-bpc RGB link without DSC: always BPC_10 with dithering disabled (dither=0).
//   - Native 8-bpc RGB link without DSC (when pipe is BPC_8):
//       * planeWide == true  (10-bit l10r or FP16 RGhA): enable spatial dithering (dither=1).
//       * planeWide == false (8-bit XRGB8888): disable dithering (dither=0) so an 8-bit
//         plane on an 8-bit link never runs meaningless dithering.
//   - DSC active or unrecognized link BPC: preserve misc unchanged.
inline uint32_t pipeMiscForLink(uint32_t misc, uint32_t ddi, uint32_t msa, uint32_t dss, bool planeWide) {
    if (isNative10BpcLink(ddi, msa, dss))
        return (misc & ~0xfcu) | 0x20u;
    if ((ddi & 0x80700000u) == 0x80000000u && (msa & 0xeeu) == 0x20u && !(dss & 0x80008000u) &&
        (misc & 0xe0u) == 0u) {
        return planeWide ? ((misc & ~0x1cu) | 0x10u) : (misc & ~0x1cu);
    }
    return misc;
}
}
