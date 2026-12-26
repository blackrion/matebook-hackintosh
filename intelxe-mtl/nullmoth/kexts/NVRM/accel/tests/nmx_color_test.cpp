// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests (ASAN+UBSan) for NMXAccel's KDK-aligned display color pipeline (nmx_color.hpp):
//   - Dirty-bit taxonomy & inherited fCurrentState plane_gamma gating
//   - Plane-0 linearization / pre-CSC degamma classification (Disable, BypassIdentity, LoadLut, Invalid)
//   - Identity vs non-linear curve precision, extended-range HDR, divergent RGB rejection, bounds checks
//   - Dual-source (dirty 0x04 | 0x20) resolution and strict MTL/BMG isolation
//   - Full round-trip with IntelXeHdr's Display 14 PRE_CSC_GAMC packDegammaTable / gammaModeCoexist
#include "../nmx_color.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace NmxColor;
using namespace NmxV3;

static uint32_t f32Bits(float v) {
    uint32_t b = 0;
    std::memcpy(&b, &v, sizeof b);
    return b;
}

struct FakeTable {
    std::vector<uint32_t> r, g, b;
    void push(float rv, float gv, float bv) {
        r.push_back(f32Bits(rv));
        g.push_back(f32Bits(gv));
        b.push_back(f32Bits(bv));
    }
    void pushMono(float v) { push(v, v, v); }
    void pushBits(uint32_t rb, uint32_t gb, uint32_t bb) {
        r.push_back(rb); g.push_back(gb); b.push_back(bb);
    }
    uint32_t count() const { return (uint32_t)r.size(); }
    void entry(uint32_t i, uint32_t &ro, uint32_t &go, uint32_t &bo) const {
        ro = r[i]; go = g[i]; bo = b[i];
    }
};

static FakeTable makeLinearTable(uint32_t n) {
    FakeTable t;
    for (uint32_t i = 0; i < n; ++i)
        t.pushMono(static_cast<float>(i) / static_cast<float>(n - 1u));
    return t;
}

static FakeTable makeSrgbDegammaTable(uint32_t n) {
    FakeTable t;
    for (uint32_t i = 0; i < n; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(n - 1u);
        const double y = (x <= 0.04045) ? (x / 12.92) : std::pow((x + 0.055) / 1.055, 2.4);
        t.pushMono(static_cast<float>(y));
    }
    return t;
}

static void testDirtyBitTaxonomyAndInheritedState() {
    // Normal live flip transaction: plane 0 surface (0x1) + timestamp (0x100)
    const ColorDirtyPlan flip = decodeDirtyBits(0x101ull);
    assert(!flip.plane0Gamma && !flip.plane1Gamma && !flip.pipePreGamma &&
           !flip.pipeCtm && !flip.pipePostGamma && !flip.pipePreCscVid && !flip.pipePostCscVid);
    assert(!flip.anyPlaneGamma() && !flip.anyDegamma() && !flip.hasUnhandledVid());
    assert(unknownDirtyBits(0x101ull) == 0ull);
    assert((0x101ull & ~kDirtyColorMask) == 0x101ull);

    // KDK IOAccelDisplayPipeTransaction2::set_plane_gamma_table(0) -> bit 2 (0x04)
    const ColorDirtyPlan p0g = decodeDirtyBits(0x105ull);
    assert(p0g.plane0Gamma && !p0g.plane1Gamma && p0g.anyPlaneGamma() && p0g.anyDegamma());
    assert(!p0g.pipePreGamma && !p0g.pipeCtm && !p0g.pipePostGamma && !p0g.hasUnhandledVid());
    assert(unknownDirtyBits(0x105ull) == 0ull);
    assert((0x105ull & ~kDirtyColorMask) == 0x101ull);

    // Plane 1 gamma -> bit 3 (0x08)
    const ColorDirtyPlan p1g = decodeDirtyBits(0x109ull);
    assert(!p1g.plane0Gamma && p1g.plane1Gamma && p1g.anyPlaneGamma() && !p1g.anyDegamma());
    assert(unknownDirtyBits(0x109ull) == 0ull);

    // Pipe pre-gamma (0x20), CTM (0x40), post-gamma (0x80), VID blobs (0x200 / 0x400), VRR (0x10000)
    const ColorDirtyPlan all = decodeDirtyBits(0x107efull);
    assert(all.plane0Gamma && all.plane1Gamma && all.pipePreGamma &&
           all.pipeCtm && all.pipePostGamma && all.pipePreCscVid && all.pipePostCscVid);
    assert(all.hasUnhandledVid());
    assert(unknownDirtyBits(0x107efull) == 0ull);
    // Pipe scaler bit 0x10 and reserved bit 0x800 must still surface as unknown
    assert(unknownDirtyBits(0x010ull) == 0x010ull);
    assert(unknownDirtyBits(0x800ull) == 0x800ull);

    // Regression: simulate IOAccelDisplayPipeTransaction2::set_transaction_args copying a cached
    // non-null plane[0].gammaTable into 1,000 subsequent flip frames with dirty=0x101 (bit 2 clear).
    FakeTable cached = makeSrgbDegammaTable(129u);
    uint64_t planeGammaEvents = 0, unhandled = 0, fbCalls = 0;
    for (int frame = 0; frame < 1000; ++frame) {
        const uint64_t dirty = (frame == 0) ? 0x105ull : 0x101ull;
        const ColorDirtyPlan p = decodeDirtyBits(dirty);
        if (p.anyPlaneGamma()) ++planeGammaEvents;
        if (p.anyDegamma()) {
            xehdr::DegammaRequest req = {};
            const DegammaAction act = classifyAndPackDegamma(
                true, cached.count(), true,
                [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { cached.entry(i, r, g, b); },
                &req);
            bool callFb = false;
            const bool ok = applyDegammaPolicy(true, true, act, callFb);
            if (callFb) ++fbCalls;
            if (!ok) ++unhandled;
        }
    }
    assert(planeGammaEvents == 1u);
    assert(fbCalls == 1u);
    assert(unhandled == 0u);
}

static void testIdentityAndDisableClassification() {
    xehdr::DegammaRequest req = {};
    auto noEntry = [](uint32_t, uint32_t &, uint32_t &, uint32_t &) { assert(false); };

    // Null table -> Disable
    assert(classifyAndPackDegamma(false, 0u, false, noEntry, &req) == DegammaAction::Disable);
    assert(req.version == 1u && req.count == 0u && req.flags == 0u && req.reserved == 0u);

    // 0-entry non-null table -> Disable
    assert(classifyAndPackDegamma(true, 0u, true, noEntry, &req) == DegammaAction::Disable);
    assert(req.version == 1u && req.count == 0u);

    // Linear identity ramps of various CoreDisplay sizes: 2, 3 (bypass), 17, 129 (Display 14), 256, 1024
    for (uint32_t n : {2u, 3u, 17u, 129u, 256u, 1024u}) {
        const FakeTable id = makeLinearTable(n);
        for (bool ext : {false, true}) {
            req = {};
            const DegammaAction act = classifyAndPackDegamma(
                true, id.count(), ext,
                [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { id.entry(i, r, g, b); },
                &req);
            assert(act == DegammaAction::BypassIdentity);
            assert(req.version == 1u && req.count == 0u && req.flags == 0u);
        }
    }

    // -0.0f at entry 0 with linear ramp is still valid identity
    FakeTable negZero;
    negZero.pushBits(0x80000000u, 0x80000000u, 0x80000000u);
    negZero.pushMono(0.5f);
    negZero.pushMono(1.0f);
    assert(classifyAndPackDegamma(
        true, negZero.count(), false,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { negZero.entry(i, r, g, b); },
        &req) == DegammaAction::BypassIdentity);
}

static void testNonIdentityAndHdrRoundTrip() {
    // Real sRGB linearization LUT (129 entries, advertised IntelXeFBPipeDegammaSize)
    const FakeTable srgb = makeSrgbDegammaTable(129u);
    xehdr::DegammaRequest req = {};
    const DegammaAction act = classifyAndPackDegamma(
        true, srgb.count(), true,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { srgb.entry(i, r, g, b); },
        &req);
    assert(act == DegammaAction::LoadLut);
    assert(req.version == 1u && req.count == 129u && req.flags == xehdr::kDegammaFlagExtended && req.reserved == 0u);
    assert(req.entries[0] == f32Bits(0.0f) && req.entries[128] == f32Bits(1.0f));

    // Round-trip directly through IntelXeFB's Display 14 PRE_CSC_GAMC packer & GAMMA_MODE coexistence
    xehdr::DegammaLut lut = {};
    assert(xehdr::packDegammaTable(req, lut));
    assert(lut.enabled && lut.extendedRange);
    assert(lut.entries[0] == 0u && lut.entries[128] == xehdr::kDegammaOne);
    // Midpoint sRGB 0.5 -> ~0.214041 -> ~0x0036CB18 in U3.24 (far from linear 0x00800000)
    assert(lut.entries[64] > 0x00350000u && lut.entries[64] < 0x00380000u);
    assert(lut.entries[129] == (3u << 24) && lut.entries[130] == (7u << 24));
    const uint32_t gm = xehdr::gammaModeCoexist(0u, true, true, lut);
    assert(gm == (xehdr::kGammaModePreCscEnable | xehdr::kGammaModePostCscEnable | xehdr::kGammaMode10Bit));

    // Subtle non-identity (shifted midpoint or shifted endpoints) must NOT be misclassified as identity
    FakeTable shiftedMid = makeLinearTable(3u);
    shiftedMid.r[1] = shiftedMid.g[1] = shiftedMid.b[1] = f32Bits(0.501f);
    assert(classifyAndPackDegamma(
        true, shiftedMid.count(), false,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { shiftedMid.entry(i, r, g, b); },
        &req) == DegammaAction::LoadLut);
    assert(req.flags == 0u && req.count == 3u);

    FakeTable liftedBlack = makeLinearTable(3u);
    liftedBlack.r[0] = liftedBlack.g[0] = liftedBlack.b[0] = f32Bits(0.01f);
    assert(classifyAndPackDegamma(
        true, liftedBlack.count(), false,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { liftedBlack.entry(i, r, g, b); },
        &req) == DegammaAction::LoadLut);

    FakeTable dimmedWhite = makeLinearTable(3u);
    dimmedWhite.r[2] = dimmedWhite.g[2] = dimmedWhite.b[2] = f32Bits(0.99f);
    assert(classifyAndPackDegamma(
        true, dimmedWhite.count(), false,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { dimmedWhite.entry(i, r, g, b); },
        &req) == DegammaAction::LoadLut);

    // Extended-range EDR curve (> 1.0 up to < 8.0): rejected when extendedRange=false, LoadLut when true
    FakeTable edr;
    edr.pushMono(0.0f);
    edr.pushMono(1.0f);
    edr.pushMono(2.5f);
    assert(classifyAndPackDegamma(
        true, edr.count(), false,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { edr.entry(i, r, g, b); },
        &req) == DegammaAction::Invalid);
    assert(classifyAndPackDegamma(
        true, edr.count(), true,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { edr.entry(i, r, g, b); },
        &req) == DegammaAction::LoadLut);
    assert(req.count == 3u && req.flags == xehdr::kDegammaFlagExtended);
    assert(xehdr::packDegammaTable(req, lut) && lut.enabled && lut.entries[128] == 0x02800000u);
}

static void testBoundsAndInvalidRejection() {
    xehdr::DegammaRequest req = {};
    auto dummy = [](uint32_t, uint32_t &r, uint32_t &g, uint32_t &b) { r = g = b = 0u; };

    // Malformed entry counts (1, > kDegammaMaxRequestEntries, huge) -> Invalid
    assert(classifyAndPackDegamma(true, 1u, true, dummy, &req) == DegammaAction::Invalid);
    assert(req.version == 0u && req.count == 0u);
    assert(classifyAndPackDegamma(true, xehdr::kDegammaMaxRequestEntries + 1u, true, dummy, &req) == DegammaAction::Invalid);
    assert(classifyAndPackDegamma(true, 0x20001u, true, dummy, &req) == DegammaAction::Invalid);

    // NaN, +Inf, -Inf, negative, >= 8.0 -> Invalid
    const uint32_t badBits[] = {
        0x7fc00000u, // qNaN
        0x7f800000u, // +Inf
        0xff800000u, // -Inf
        f32Bits(-0.001f),
        f32Bits(8.0f),
        f32Bits(16.0f),
    };
    for (uint32_t bad : badBits) {
        FakeTable t;
        t.pushMono(0.0f);
        t.pushBits(bad, bad, bad);
        t.pushMono(1.0f);
        assert(classifyAndPackDegamma(
            true, t.count(), true,
            [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { t.entry(i, r, g, b); },
            &req) == DegammaAction::Invalid);
    }

    // Divergent R/G/B channels must fail closed (Display 14 PRE_CSC_GAMC is single-channel)
    FakeTable divG = makeLinearTable(3u);
    divG.g[1] = f32Bits(0.55f);
    assert(classifyAndPackDegamma(
        true, divG.count(), true,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { divG.entry(i, r, g, b); },
        &req) == DegammaAction::Invalid);

    FakeTable divB = makeLinearTable(3u);
    divB.b[2] = f32Bits(0.95f);
    assert(classifyAndPackDegamma(
        true, divB.count(), true,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { divB.entry(i, r, g, b); },
        &req) == DegammaAction::Invalid);

    // Works safely with outReq == nullptr (classification-only path)
    const FakeTable srgb = makeSrgbDegammaTable(5u);
    assert(classifyAndPackDegamma(
        true, srgb.count(), false,
        [&](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { srgb.entry(i, r, g, b); },
        nullptr) == DegammaAction::LoadLut);
}

static void testDualSourceResolutionAndMtlBmgPolicy() {
    bool usePlane = false;

    // Single source pass-through
    assert(resolveDualDegamma(true, DegammaAction::LoadLut, false, DegammaAction::Disable, usePlane) == DegammaAction::LoadLut && usePlane);
    assert(resolveDualDegamma(false, DegammaAction::Disable, true, DegammaAction::LoadLut, usePlane) == DegammaAction::LoadLut && !usePlane);
    assert(resolveDualDegamma(true, DegammaAction::BypassIdentity, false, DegammaAction::Disable, usePlane) == DegammaAction::BypassIdentity && usePlane);

    // Dual source: one LoadLut + one Bypass/Disable -> pick the LoadLut
    assert(resolveDualDegamma(true, DegammaAction::LoadLut, true, DegammaAction::BypassIdentity, usePlane) == DegammaAction::LoadLut && usePlane);
    assert(resolveDualDegamma(true, DegammaAction::Disable, true, DegammaAction::LoadLut, usePlane) == DegammaAction::LoadLut && !usePlane);

    // Dual source: both Bypass/Disable -> Disable if both Disable, else BypassIdentity
    assert(resolveDualDegamma(true, DegammaAction::Disable, true, DegammaAction::Disable, usePlane) == DegammaAction::Disable);
    assert(resolveDualDegamma(true, DegammaAction::BypassIdentity, true, DegammaAction::Disable, usePlane) == DegammaAction::BypassIdentity);

    // Dual source: two independent non-identity curves -> fail closed (single PRE_CSC_GAMC block)
    assert(resolveDualDegamma(true, DegammaAction::LoadLut, true, DegammaAction::LoadLut, usePlane) == DegammaAction::Invalid);
    // Any Invalid contaminates result -> fail closed
    assert(resolveDualDegamma(true, DegammaAction::Invalid, true, DegammaAction::BypassIdentity, usePlane) == DegammaAction::Invalid);
    assert(resolveDualDegamma(true, DegammaAction::BypassIdentity, true, DegammaAction::Invalid, usePlane) == DegammaAction::Invalid);

    // Strict MTL vs BMG isolation matrix
    bool callFb = false;
    // BMG (uma=false): NEVER calls IntelXeFBPipeDegamma; identity/disable bypassed cleanly, real LUT fails closed
    assert(applyDegammaPolicy(false, true, DegammaAction::Disable, callFb) && !callFb);
    assert(applyDegammaPolicy(false, true, DegammaAction::BypassIdentity, callFb) && !callFb);
    assert(!applyDegammaPolicy(false, true, DegammaAction::LoadLut, callFb) && !callFb);
    assert(!applyDegammaPolicy(false, false, DegammaAction::Invalid, callFb) && !callFb);

    // MTL SDR without IntelXeFBPipeDegammaSize (uma=true, hwDegammaReady=false):
    assert(applyDegammaPolicy(true, false, DegammaAction::Disable, callFb) && !callFb);
    assert(applyDegammaPolicy(true, false, DegammaAction::BypassIdentity, callFb) && !callFb);
    assert(!applyDegammaPolicy(true, false, DegammaAction::LoadLut, callFb) && !callFb);

    // MTL HDR-ready (uma=true, hwDegammaReady=true): calls FB for Disable, BypassIdentity (count=0), and LoadLut
    assert(applyDegammaPolicy(true, true, DegammaAction::Disable, callFb) && callFb);
    assert(applyDegammaPolicy(true, true, DegammaAction::BypassIdentity, callFb) && callFb);
    assert(applyDegammaPolicy(true, true, DegammaAction::LoadLut, callFb) && callFb);
    assert(!applyDegammaPolicy(true, true, DegammaAction::Invalid, callFb) && !callFb);
}

static void testAlternatingDegammaAndRejectedFrames() {
    FakeTable curve = makeSrgbDegammaTable(129);
    FakeTable identity = makeLinearTable(129);
    const FakeTable *plane = nullptr, *pipe = nullptr;
    unsigned reads = 0, writes = 0, releases = 0;
    uint32_t liveMid = 0;
    auto send = [&](xehdr::DegammaRequest *req) {
        ++writes;
        liveMid = req ? req->entries[req->count / 2] : 0;
        return true;
    };
    auto release = [&](xehdr::DegammaRequest *req) { ++releases; delete req; };
    auto prepare = [&](uint64_t dirty) {
        const auto plan = decodeDirtyBits(dirty);
        bool usePlane = false;
        xehdr::DegammaRequest *chosen = nullptr;
        const auto action = resolveTransactionDegamma(plan, true, [&](bool fromPlane) {
            ++reads;
            const auto *t = fromPlane ? plane : pipe;
            if (!t) return DegammaAction::Disable;
            auto *req = new xehdr::DegammaRequest{};
            const auto act = classifyAndPackDegamma(true, t->count(), false,
                [t](uint32_t i, uint32_t &r, uint32_t &g, uint32_t &b) { t->entry(i, r, g, b); }, req);
            if (act == DegammaAction::LoadLut) chosen = req;
            else delete req;
            return act;
        }, usePlane);
        bool call = false;
        if (plan.anyDegamma()) assert(applyDegammaPolicy(true, true, action, call));
        return PendingDegamma{chosen, call, plan.plane0Gamma, usePlane};
    };

    plane = &curve;
    auto a = prepare(0x04);
    assert(writes == 0 && a.usePlane && a.finish(true, send, release));
    assert(liveMid == curve.r[64] && writes == 1);
    pipe = &identity; // B inherits A's non-identity plane table.
    auto b = prepare(0x20);
    assert(b.usePlane && b.finish(true, send, release));
    assert(liveMid == curve.r[64] && writes == 2 && reads == 4);
    auto c = prepare(0x101);
    assert(!c.pending && c.finish(true, send, release));
    assert(reads == 4 && writes == 2 && releases == 2);

    // A rejected surface, failed producer wait or lost binding must discard, even
    // if a stale success arrives later. Explicit disables are deferred too.
    auto rejected = prepare(0x105);
    assert(rejected.pending && rejected.finish(false, send, release));
    assert(rejected.finish(true, send, release) && releases == 3 && writes == 2);
    plane = &identity;
    auto disable = prepare(0x105);
    assert(disable.pending && !disable.request && disable.finish(false, send, release));
    assert(writes == 2 && liveMid == curve.r[64]);
    auto colorOnly = prepare(0x04);
    assert(colorOnly.finish(true, send, release) && writes == 3 && !liveMid);

    pipe = &curve;
    auto reverse = prepare(0x04);
    assert(!reverse.usePlane && reverse.finish(true, send, release));
    assert(liveMid == curve.r[64] && writes == 4 && releases == 4);

    PendingDegamma next = {}, current = {};
    auto old = prepare(0x125);
    auto replacement = prepare(0x125);
    next.take(old, release);
    next.take(replacement, release);
    assert(!old.pending && !replacement.pending && releases == 5 && writes == 4);
    current.take(next, release);
    assert(!next.pending && current.pending);
    current.discard(release); // failed flip completion
    assert(current.finish(true, send, release) && writes == 4 && releases == 6);
}

int main() {
    testAlternatingDegammaAndRejectedFrames();
    testDirtyBitTaxonomyAndInheritedState();
    testIdentityAndDisableClassification();
    testNonIdentityAndHdrRoundTrip();
    testBoundsAndInvalidRejection();
    testDualSourceResolutionAndMtlBmgPolicy();
    puts("nmx_color_test OK");
    return 0;
}
