/*
 * NMXAccel (kexts/NVRM/accel, PolyForm Noncommercial 1.0.0 with the rest of this directory):
 * Pure, host-testable KDK-aligned display pipe color pipeline helpers (dirty-bit decoding,
 * plane-0 linearization / pre-CSC degamma classification & packing, dual-source resolution,
 * and strict MTL/BMG isolation). Zero FPU, zero allocation.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#include <stdint.h>
#include "nmx_v3_admission.hpp"
#include "../../../../kernel/IntelXeFB/IntelXeHdr.hpp"

namespace NmxColor {

// Decoded color-pipeline dirty flags from IOAccelDisplayPipeTransaction2::getTransactionDirtyBits()
// Verified against macOS 26.7.3 (25G342) KDK IOAcceleratorFamily2 + AppleIntelICLGraphics::DecodeTransaction:
//   0x0004 (bit 2): set_plane_gamma_table(0, ...)   -> plane 0 linearization / degamma LUT
//   0x0008 (bit 3): set_plane_gamma_table(1, ...)   -> plane 1 gamma LUT (unsupported on 1-plane pipe)
//   0x0020 (bit 5): set_pipe_pregamma_table(...)    -> pipe pre-CSC degamma LUT
//   0x0040 (bit 6): set_transaction_args (CTM)      -> pipe 3x3 (+offset) color matrix
//   0x0080 (bit 7): set_pipe_postgamma_table(...)   -> pipe post-CSC 10-bit gamma LUT
//   0x0200 (bit 9): set_pipe_precsclinearization_vid  (vendor-private blob -> fail closed)
//   0x0400 (bit 10): set_pipe_postcscgamma_vid        (vendor-private blob -> fail closed)
// Note: IOAccelDisplayPipeTransaction2::set_transaction_args copies pipe->fCurrentState into every
// subsequent transaction when the corresponding dirty bit is clear, so callers MUST gate on these
// dirty bits rather than testing getPlaneGammaTable(0) != nullptr unconditionally.
struct ColorDirtyPlan {
    bool plane0Gamma;
    bool plane1Gamma;
    bool pipePreGamma;
    bool pipeCtm;
    bool pipePostGamma;
    bool pipePreCscVid;
    bool pipePostCscVid;

    bool anyPlaneGamma() const { return plane0Gamma || plane1Gamma; }
    bool anyDegamma() const { return plane0Gamma || pipePreGamma; }
    bool hasUnhandledVid() const { return pipePreCscVid || pipePostCscVid; }
};

inline ColorDirtyPlan decodeDirtyBits(uint64_t dirty) {
    return {
        (dirty & NmxV3::kDirtyPlane0Gamma) != 0ull,
        (dirty & NmxV3::kDirtyPlane1Gamma) != 0ull,
        (dirty & NmxV3::kDirtyPipePreGamma) != 0ull,
        (dirty & NmxV3::kDirtyPipeCtm) != 0ull,
        (dirty & NmxV3::kDirtyPipePostGamma) != 0ull,
        (dirty & NmxV3::kDirtyPipePreCscVid) != 0ull,
        (dirty & NmxV3::kDirtyPipePostCscVid) != 0ull,
    };
}

enum class DegammaAction : uint8_t {
    Invalid = 0,    // Bad count, NaN/Inf/negative/out-of-range, or divergent R/G/B channels -> fail closed
    Disable,        // Null or 0-entry table -> disable PRE_CSC_GAMMA_ENABLE
    BypassIdentity, // Valid single-channel linear identity ramp on [0.0, 1.0] -> bypass (disable HW LUT)
    LoadLut,        // Valid non-identity single-channel curve -> load into Display 14 PRE_CSC_GAMC
};

// Pure-integer check whether sampleU3_24 at knot `index` of a `count`-entry table on [0.0, 1.0]
// matches the exact linear identity ramp y(i) = i / (count - 1).
// Endpoints (i=0 -> 0.0, i=count-1 -> 1.0) are exact; interior knots allow <= 1 U3.24 LSB (~6e-8)
// for IEEE-754 float32 rounding of i / float(count - 1).
inline bool isIdentitySampleU3_24(uint32_t sampleU3_24, uint32_t index, uint32_t count) {
    if (count < 2u || index >= count) return false;
    const uint32_t denom = count - 1u;
    if (index == 0u) return sampleU3_24 == 0u;
    if (index == denom) return sampleU3_24 == xehdr::kDegammaOne;
    const uint32_t expected = (uint32_t)(((uint64_t)index * xehdr::kDegammaOne + (denom / 2u)) / denom);
    const uint32_t diff = sampleU3_24 >= expected ? (sampleU3_24 - expected) : (expected - sampleU3_24);
    return diff <= 1u;
}

// Validate a CoreDisplay gamma/linearization table (plane-0 or pipe pre-gamma) in pure integer math
// and classify it as Disable / BypassIdentity / LoadLut / Invalid.
// If outReq is non-null:
//   - On Disable / BypassIdentity: writes the 16-byte disable header {version=1, flags=0, count=0, reserved=0}.
//   - On LoadLut: fills version=1, flags=(extendedRange ? kDegammaFlagExtended : 0), count, reserved=0, entries[0..count-1].
//   - On Invalid: zeroes the header (version=0, count=0).
template<class GetEntry>
inline DegammaAction classifyAndPackDegamma(bool hasTable, uint32_t count, bool extendedRange,
                                            GetEntry getEntry, xehdr::DegammaRequest *outReq) {
    if (outReq) {
        outReq->version = 0u;
        outReq->flags = 0u;
        outReq->count = 0u;
        outReq->reserved = 0u;
    }
    if (!hasTable || count == 0u) {
        if (outReq) outReq->version = 1u;
        return DegammaAction::Disable;
    }
    if (count < 2u || count > xehdr::kDegammaMaxRequestEntries)
        return DegammaAction::Invalid;

    const uint32_t maxSample = extendedRange ? xehdr::kDegammaMax : xehdr::kDegammaOne;
    bool isIdentity = true;
    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t rBits = 0u, gBits = 0u, bBits = 0u;
        getEntry(i, rBits, gBits, bBits);
        uint32_t ur = 0u, ug = 0u, ub = 0u;
        if (!xehdr::f32ToU3_24(rBits, maxSample, ur) ||
            !xehdr::f32ToU3_24(gBits, maxSample, ug) ||
            !xehdr::f32ToU3_24(bBits, maxSample, ub) ||
            ur != ug || ug != ub) {
            return DegammaAction::Invalid;
        }
        if (isIdentity && !isIdentitySampleU3_24(ur, i, count))
            isIdentity = false;
        if (outReq) outReq->entries[i] = rBits;
    }

    if (isIdentity) {
        if (outReq) {
            outReq->version = 1u;
            outReq->flags = 0u;
            outReq->count = 0u;
            outReq->reserved = 0u;
        }
        return DegammaAction::BypassIdentity;
    }
    if (outReq) {
        outReq->version = 1u;
        outReq->flags = extendedRange ? xehdr::kDegammaFlagExtended : 0u;
        outReq->count = count;
        outReq->reserved = 0u;
    }
    return DegammaAction::LoadLut;
}

// Resolve the effective sources for a single PRE_CSC_GAMC block. Presence includes inherited tables.
//   - If either effective source is Invalid -> fail closed (Invalid).
//   - If both are non-identity LoadLut -> fail closed (Invalid; cannot silently drop one curve).
//   - If one is LoadLut and the other is Disable/BypassIdentity -> select the LoadLut source.
//   - If both are Disable/BypassIdentity -> Disable if both Disable, else BypassIdentity.
inline DegammaAction resolveDualDegamma(bool hasPlane0, DegammaAction plane0,
                                        bool hasPipePre, DegammaAction pipePre,
                                        bool &usePlane0) {
    usePlane0 = false;
    if (!hasPlane0 && !hasPipePre) return DegammaAction::Disable;
    if (hasPlane0 && !hasPipePre) { usePlane0 = true; return plane0; }
    if (!hasPlane0 && hasPipePre) { usePlane0 = false; return pipePre; }

    if (plane0 == DegammaAction::Invalid || pipePre == DegammaAction::Invalid)
        return DegammaAction::Invalid;
    if (plane0 == DegammaAction::LoadLut && pipePre == DegammaAction::LoadLut)
        return DegammaAction::Invalid;
    if (plane0 == DegammaAction::LoadLut) { usePlane0 = true; return DegammaAction::LoadLut; }
    if (pipePre == DegammaAction::LoadLut) { usePlane0 = false; return DegammaAction::LoadLut; }
    usePlane0 = true;
    return (plane0 == DegammaAction::Disable && pipePre == DegammaAction::Disable)
        ? DegammaAction::Disable
        : DegammaAction::BypassIdentity;
}

// Dirty bits trigger evaluation. On UMA the transaction already contains the other
// source inherited from fCurrentState. Leave BMG's dirty-only validation unchanged.
template<class Classify>
inline DegammaAction resolveTransactionDegamma(const ColorDirtyPlan &plan, bool uma, Classify classify,
                                              bool &usePlane) {
    usePlane = false;
    if (!plan.anyDegamma()) return DegammaAction::Disable;
    const bool plane = uma || plan.plane0Gamma;
    const bool pipe = uma || plan.pipePreGamma;
    const auto a = plane ? classify(true) : DegammaAction::Disable;
    const auto b = pipe ? classify(false) : DegammaAction::Disable;
    return resolveDualDegamma(plane, a, pipe, b, usePlane);
}

// A frame owns its packed request until the matching present succeeds or is discarded.
// A pending null request means an explicit disable, distinct from an unchanged frame.
struct PendingDegamma {
    xehdr::DegammaRequest *request;
    bool pending, planeDirty, usePlane;

    template<class Release>
    void discard(Release release) {
        finish(false, [](xehdr::DegammaRequest *) { return false; }, release);
    }

    template<class Release>
    void take(PendingDegamma &src, Release release) {
        discard(release);
        *this = src;
        src = {};
    }

    template<class Send, class Release>
    bool finish(bool accepted, Send send, Release release) {
        if (!pending) return true;
        auto *req = request;
        *this = {};
        const bool ok = !accepted || send(req);
        if (req) release(req);
        return ok;
    }
};

// Strict MTL/BMG execution policy for a resolved DegammaAction:
//   - Returns true if the transaction's degamma requirement is faithfully satisfied (either via
//     calling IntelXeFBPipeDegamma when shouldCallFb==true, or via exact hardware bypass when
//     shouldCallFb==false).
//   - Returns false (fail closed -> increment color_unhandled) if action is Invalid or if a
//     non-identity LoadLut arrives on a platform/head without HW degamma (e.g. BMG dGPU or SDR head).
inline bool applyDegammaPolicy(bool uma, bool hwDegammaReady, DegammaAction action, bool &shouldCallFb) {
    shouldCallFb = false;
    const bool canProgramHw = uma && hwDegammaReady;
    switch (action) {
    case DegammaAction::Invalid:
        return false;
    case DegammaAction::Disable:
    case DegammaAction::BypassIdentity:
        shouldCallFb = canProgramHw;
        return true;
    case DegammaAction::LoadLut:
        if (!canProgramHw) return false;
        shouldCallFb = true;
        return true;
    }
    return false;
}

} // namespace NmxColor
