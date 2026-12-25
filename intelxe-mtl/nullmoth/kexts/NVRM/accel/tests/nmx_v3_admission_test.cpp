#include "../nmx_v3_admission.hpp"
#include "../../../NVRMAGDC/nvrm-agdc-k5.h"
#include "../../../../../kernel/IntelXeFB/IntelXeCtm.hpp"
#include "../../../../../kernel/IntelXeFB/IntelXeHdr.hpp"
#include <cassert>
#include <cstdio>
#include <thread>
#define NMX_PACKED_HOST
#include "../nvrm-accel.cpp"
#undef NMX_PACKED_HOST
using namespace NmxV3;

static void packedTraceTest() {
    PackedTrace::Window w{};
    assert(!w.active(false, 10, true) && !w.until);
    assert(!w.active(true, 10, false) && w.active(true, 11, true));
    assert(!w.active(false, 12, false) && w.active(true, 3000010, false));
    assert(!w.active(true, 3000011, false));
    PackedTrace::Ring r{};
    for (unsigned i = 1; i <= r.capacity + 2; ++i) assert(r.push({}) == i);
    assert(r.overflow == 2 && r.rows[0].seq == r.capacity + 1 && r.rows[2].seq == 3);
    r.update(1, PackedTrace::Flip, 33);
    assert(!r.rows[0].cookie && r.dropped == 1);
    assert(r.take() && !r.push({}) && r.dropped == 2);
    r.release();
    r.update(r.last, PackedTrace::Flip, 44);
    assert(r.rows[1].cookie == 44 && r.rows[1].route == PackedTrace::Flip);
}

struct Request {
    unsigned sid, plane, format, width, height, pitch, cpp;
    uint64_t bytes;
    bool task, owner, descriptor;
};
static void transactionMatrix() {
    xectm::Matrix m = {{0x3f800000,0xbe800000,0x3e000000,0, 0,0x3f400000,0,0, 0,0,0x3f000000,0}};
    xectm::Request r;
    assert(xectm::convert(m, {}, r) && r.active && r.version == 1);
    assert(r.coeff[0] == 0x78009800 && r.coeff[1] == 0x28000000 && r.coeff[2] == 0xc00 && r.coeff[5] == 0x08000000);
    assert(!xectm::convert(m, {{1}}, r) && !xectm::convert({}, {}, r));
    m.value[7] = 1; assert(!xectm::convert(m, {}, r));
    m.value[7] = 0x80000000; assert(xectm::convert(m, {}, r));
    m.value[0] = 0x7fc00000; assert(!xectm::convert(m, {}, r));
    m.value[0] = 0xff800000; assert(!xectm::convert(m, {}, r));
    // CTM v2 promotion, offset validation, and DegammaRequest ABI alignment
    const xectm::ExtendedRequest v2FromV1 = xectm::fromBaseRequest(r);
    assert(xectm::validExtendedRequest(v2FromV1) && !xectm::hasOffsets(v2FromV1));
    xectm::Matrix mOff = {{0x3f800000,0,0,0x3e800000, 0,0x3f800000,0,0xbf000000, 0,0,0x3f800000,0}};
    xectm::ExtendedRequest ext = {};
    assert(xectm::convertWithOffset(mOff, {}, ext) && xectm::validExtendedRequest(ext) && xectm::hasOffsets(ext));
    xehdr::DegammaRequest dreq = {};
    xehdr::DegammaLut dlut = {};
    dreq.version = 1u; dreq.count = 2u; dreq.entries[0] = 0u; dreq.entries[1] = 0x3f800000u;
    assert(xehdr::packDegammaTable(dreq, dlut) && dlut.enabled && dlut.entries[128] == xehdr::kDegammaOne);
    dreq.count = 0u;
    assert(xehdr::packDegammaTable(dreq, dlut) && !dlut.enabled);
}
static uint32_t readU32(const uint8_t *p, unsigned off) {
    return uint32_t(p[off]) | (uint32_t(p[off + 1]) << 8) | (uint32_t(p[off + 2]) << 16) | (uint32_t(p[off + 3]) << 24);
}
static uint64_t agdcPixelFormatToIop(uint32_t agdcFmt) {
    // Exact bit mapping verified in IOPresentment::AGDCPixelFormatTypeToIOPresentment
    return (uint64_t(agdcFmt & 0x30003u) << 32) | (uint64_t(agdcFmt & 0x40004u) << 34);
}
static void agdcK5PixelFormatTest() {
    const uint32_t t[NVK5_TIMING_WORDS] = {
        NVK5_TIMING_TAG, 798720000u, 2880u, 2928u, 2960u, 3250u,
        1920u, 1944u, 1950u, 2048u, 120000u, 0u, 0u
    };
    struct NVAGDCFBExtCap in = {}, out = {};
    in.fbIndex = 0; in.type = NVK5_CAP_PLANESCALER;
    int why = 0; int32_t idx = -1;
    // Default / BMG / 8-bit head: pixelFormats == 0 or NVK5_PIXFMT_BGRA -> BGRA only (0x10001)
    struct nvk5_head hDef = { t, sizeof t, 0, 0 };
    assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &in, sizeof in, &out, sizeof out, &hDef, 1, &why, &idx) == NVK5_R_CAPS);
    assert(readU32(out.entry[0], 0x034) == NVK5_PIXFMT_BGRA && readU32(out.entry[0], 0x1bc) == NVK5_PIXFMT_BGRA);
    assert(agdcPixelFormatToIop(readU32(out.entry[0], 0x034)) == kIopPixelFormatBgra);
    assert((agdcPixelFormatToIop(readU32(out.entry[0], 0x034)) & kIopPixelFormatL10r) == 0);
    // Legacy nvk5_answer wrapper keeps BGRA-only bit-for-bit
    out = {};
    assert(nvk5_answer(NVK5_CMD_FBCAPEX, &in, sizeof in, &out, sizeof out, t, sizeof t, &why) == NVK5_R_CAPS);
    assert(readU32(out.entry[0], 0x034) == NVK5_PIXFMT_BGRA && readU32(out.entry[0], 0x1bc) == NVK5_PIXFMT_BGRA);
    // MTL UMA packed10 head: BGRA | l10r (0x30003), without RGhA (0x40004)
    out = {};
    struct nvk5_head h10 = { t, sizeof t, 1024, NVK5_PIXFMT_BGRA | NVK5_PIXFMT_L10R };
    assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &in, sizeof in, &out, sizeof out, &h10, 1, &why, &idx) == NVK5_R_CAPS);
    assert(readU32(out.entry[0], 0x034) == 0x00030003u && readU32(out.entry[0], 0x1bc) == 0x00030003u);
    assert(agdcPixelFormatToIop(readU32(out.entry[0], 0x034)) == (kIopPixelFormatBgra | kIopPixelFormatL10r));
    assert(readU32(out.entry[0], 0x024) == 1920u && readU32(out.entry[0], 0x028) == 2880u);
    assert(readU32(out.entry[0], 0x02c) == 1920u && readU32(out.entry[0], 0x030) == 2880u);
}
int main() {
    agdcK5PixelFormatTest();
    packedTraceTest();
    transactionMatrix();
    constexpr uint64_t kRghaMask = 0x0004000400000000ull;
    static_assert(kIopPixelFormatRgha == kRghaMask, "RGhA IOP pixel format mask");
    assert(iopPixelFormatMask(false, false) == kIopPixelFormatsLegacy);
    assert(iopPixelFormatMask(false, true) == kIopPixelFormatsLegacy);
    assert(iopPixelFormatMask(false, true, true) == kIopPixelFormatsLegacy); // BMG zero regression even with hdrReady
    assert(iopPixelFormatMask(true, false) == (kIopPixelFormatsLegacy | kIopPixelFormatBgra));
    assert((iopPixelFormatMask(true, false) & kIopPixelFormatL10r) == 0);
    assert((iopPixelFormatMask(true, false) & kRghaMask) == 0);
    assert(iopPixelFormatMask(true, true) == (kIopPixelFormatsLegacy | kIopPixelFormatBgra | kIopPixelFormatL10r));
    assert((iopPixelFormatMask(true, true) & kRghaMask) == 0);
    assert(iopPixelFormatMask(true, false, true) == (kIopPixelFormatsLegacy | kIopPixelFormatBgra | kIopPixelFormatRgha));
    assert(iopPixelFormatMask(true, true, true) == (kIopPixelFormatsLegacy | kIopPixelFormatBgra | kIopPixelFormatL10r | kIopPixelFormatRgha));

    // Presence probe (reason=203 root-cause guard) & scanout geometry for 4-bpp vs 8-bpp RGhA
    assert(isPresenceProbe(0, 0, 0, 0, 0));
    assert(!isPresenceProbe(4, 0, 0, 0, 0));
    assert(!isPresenceProbe(0, 4096, 2880, 1920, 11520));
    assert(scanoutGeometryOk(2880, 1920, 11520, 11520ull * 1920, 2880, 1920, 11520, false));
    assert(!scanoutGeometryOk(2880, 1920, 23040, 23040ull * 1920, 2880, 1920, 11520, false)); // rejected without hdrReady
    assert(scanoutGeometryOk(2880, 1920, 23040, 23040ull * 1920, 2880, 1920, 11520, true));   // 8-bpp RGhA admitted with hdrReady
    assert(!scanoutGeometryOk(2880, 1920, 23040, 23040ull * 1920 - 1, 2880, 1920, 11520, true)); // short buffer
    assert(!scanoutGeometryOk(2880, 1920, 23000, 23000ull * 1920, 2880, 1920, 11520, true)); // pitch < w*8 / unaligned

    // Dirty-bit taxonomy (other_dirty=0x101 = plane0 | timestamp -> 0 unknown bits;
    // 0x004/0x008 are plane 0/1 gamma in kDirtyColorMask per KDK IOAcceleratorFamily2)
    assert(unknownDirtyBits(0x101ull) == 0ull);
    assert(unknownDirtyBits(0x10101ull) == 0ull);
    assert(unknownDirtyBits(0x6ecull) == 0ull);
    assert((0x105ull & ~kDirtyColorMask) == 0x101ull);
    assert((0x109ull & ~kDirtyColorMask) == 0x101ull);
    assert(unknownDirtyBits(0x901ull) == 0x800ull);

    // FP16 RGhA (cpp == 8) opt-in admission & bounds validation; w30r strictly excluded from direct scanout
    {
        Request rghaReq = {7, 0, kFmtRgha, 64, 16, 512, 8, 8192, true, false, false};
        Surface rghaSurf = {1, 64, 16, 512, 7, kFmtRgha};
        assert(requestFormat(rghaReq, true, true) == Format);
        assert(requestFormat(rghaReq, true, true, false) == Format);
        assert(requestFormat(rghaReq, true, false, true) == Ok);
        assert(validate(rghaReq, rghaSurf, true, 8192, 0, 0, 8) == Ok);
        assert(validate(rghaReq, rghaSurf, true, 8192, 0, 0, 4) == Format);
        // Undersized pitch for 8 B/px (would pass pitch/4 but MUST fail pitch/8)
        rghaReq.pitch = 256; rghaSurf.pitch = 256;
        assert(validate(rghaReq, rghaSurf, true, 8192, 0, 0, 8) == Bounds);
        // Unaligned pitch for 8 B/px
        rghaReq.pitch = 516; rghaSurf.pitch = 516; rghaReq.bytes = 12288;
        assert(validate(rghaReq, rghaSurf, true, 12288, 0, 0, 8) == Bounds);
        // Wrong cpp=8 for BGRA/l10r/w30r must be rejected even with hdrReady
        Request bad8 = {7, 0, kFmtL10r, 64, 16, 512, 8, 8192, true, false, false};
        assert(requestFormat(bad8, true, true, true) == Format);
        bad8.format = kFmtW30r;
        assert(requestFormat(bad8, true, true, true) == Format);

        assert(primaryRgha(true, 0, true, kFmtRgha, 8));
        assert(!primaryRgha(true, 0, false, kFmtRgha, 8));
        assert(!primaryRgha(false, 0, true, kFmtRgha, 8)); // BMG
        assert(!primaryRgha(true, 1, true, kFmtRgha, 8));  // non-primary head
        assert(!primaryRgha(true, 0, true, kFmtRgha, 4));  // wrong cpp
        assert(!primaryHdr(true, 0, true, true, kFmtW30r, 4)); // w30r never direct scanout
        assert(firstTileHdr(0, false, true, kFmtRgha, 8, true, true));
        assert(firstTileHdr(4, false, true, kFmtRgha, 8, true, true));
        assert(!firstTileHdr(1, false, true, kFmtRgha, 8, true, true));
        assert(!firstTileHdr(4, true, true, kFmtW30r, 4, true, true));
    }
    for (unsigned op = 0; op <= 4; ++op) {
        constexpr unsigned l10r = 0x6c313072;
        assert(firstTile10(op, true, l10r, 4, true, true) == (op == 0 || op == 4));
        assert(!firstTile10(op, false, l10r, 4, true, true));
        assert(!firstTile10(op, true, l10r, 4, false, true));
        assert(!firstTile10(op, true, l10r, 4, true, false));
        assert(!firstTile10(op, true, l10r, 8, true, true));
        assert(!firstTile10(op, true, 0x77333072, 4, true, true));
        assert(!firstTile10(op, true, 0x42475241, 4, true, true));
    }
    const unsigned formats[] = {0x6c313072u, 0x77333072u};
    for (unsigned fmt : formats) {
        Request p = {1, 0, fmt, 64, 16, 256, 4, 4096, true, false, false};
        Surface surface = {0, 64, 16, 256, 1, fmt};
        assert(request(p, true) == Format && requestFormat(p, true, true) == Ok);
        assert(primary10(true, 0, true, fmt, 4) == (fmt == 0x6c313072u));
        assert(!primary10(true, 1, true, fmt, 4) && !primary10(true, 0, true, fmt, 8));
        assert(!primary10(false, 0, true, fmt, 4) && !primary10(true, 0, false, fmt, 4));
        assert(validate(p, surface, true, 4096, 0, 0, 4) == Ok);
        assert(validate(p, surface, true, 4096, 0, 0, 8) == Format);
        p.cpp = 8; assert(requestFormat(p, true, true) == Format);
        p.cpp = 4; p.pitch = 252; surface.pitch = 252;
        assert(validate(p, surface, true, 4096, 0, 0, 4) == Bounds);
    }
    assert(!packed10(0x5231306bu) && !packed10(0x42475241u));
    History h = {};
    Stats stats = {};
    uint64_t expected[Count] = {};
    auto expect = [&](Reason actual, Reason want, unsigned sid = 1) {
        assert(actual == want);
        if (actual != Ok) {
            stats.reject(actual, sid);
            ++expected[want];
            assert(stats.last == ((uint64_t(want) << 32) | sid));
        }
        for (unsigned i = 0; i < Count; ++i) assert(stats.counts[i] == expected[i]);
    };
    const Surface first = {0, 64, 16, 256, 1, 0x42475241};
    Surface s = first;
    assert(!h.contains(s));
    h.note(s);
    h.note(s);
    assert(h.next == 1);
    expect(conflict(false, h.check(s), false), Presented);
    expect(conflict(true, h.check(s), true), Scan);
    ++s.trace;
    expect(conflict(false, h.check(s), false), Ok);
    expect(conflict(true, h.check(s), false), Scan);
    expect(conflict(false, h.check(s), true), Resource);
    s.width = 32;
    expect(h.check(s), Ok);
    h.note(s);
    assert(h.contains(s));
    for (unsigned i = 2; i <= 8; ++i) {
        auto other = s;
        other.sid = i;
        other.trace = i;
        h.note(other);
    }
    assert(!h.contains(first) && h.contains(s));
    auto ninth = s;
    ninth.sid = 9;
    ninth.trace = 9;
    h.note(ninth);
    assert(!h.contains(s) && h.contains(ninth));
    expect(h.check(s), Presented); // eviction cannot revoke HOST exclusion
    s.trace = 10;
    expect(h.check(s), Ok);
    for (unsigned i = 1; i <= 25; ++i) {
        auto other = s;
        other.sid += 256 * i;
        other.trace += i;
        h.note(other);
    }
    s.sid += 256 * 16;
    s.trace += 16;
    expect(h.check(s), HistoryUnavailable, s.sid);
    s.trace = 36;
    expect(h.check(s), Ok);

    const Request good = {1, 0, first.format, 64, 16, 256, 4, 4096, true, false, false};
    auto p = good;
    expect(request(p, true), Ok);
    expect(request(p, false), Disabled);
    p.task = false; expect(request(p, true), BadRequest);
    p = good; p.sid = 0; expect(request(p, true), BadRequest, 0);
    p = good; p.owner = true; expect(request(p, true), BadRequest);
    p = good; p.descriptor = true; expect(request(p, true), BadRequest);
    p = good; p.plane = 1; expect(request(p, true), Plane);
    p = good; p.cpp = 8; expect(request(p, true), Format);
    p = good; p.format = 0; expect(request(p, true), Format);
    p.format = 0x52474241; expect(request(p, true), Ok);
    p = good; s = first;
    auto check = [&]() { return validate(p, s, true, p.bytes, 0, 0, 4); };
    expect(check(), Ok);
    expect(validate(p,s,false,0,0,0,4), Descriptor);
    expect(validate(p,s,true,4095,0,0,4), Length);
    expect(validate(p,s,true,4096,1,0,4), Offset);
    expect(validate(p,s,true,4096,0,1,4), Plane);
    expect(validate(p,s,true,4096,0,0,2), Format);
    p.bytes = 4095; expect(check(), Alignment);
    p = good; ++s.format; expect(check(), Format);
    s = first; ++s.width; expect(check(), Geometry);
    s = first; ++s.height; expect(check(), Geometry);
    s = first; ++s.pitch; expect(check(), Geometry);
    s = first; ++s.sid; expect(check(), Geometry);
    s = first; s.pitch = p.pitch = 0; expect(check(), Geometry);
    s.pitch = p.pitch = 255; expect(check(), Bounds);
    s.pitch = p.pitch = 257; expect(check(), Bounds);
    s = first; p = good; p.bytes = 0; expect(check(), Bounds);
    for (auto r : {BadVersion, BadRelease, Lookup, FamilyLock, ScanLock}) expect(r, r, 0xffffffffu);
    for (unsigned i = 1; i < Count; ++i) assert(stats.counts[i]);
    Stats raced = {};
    auto writer = [&](Reason r) { for (int i=0; i<10000; ++i) raced.reject(r, ~unsigned(r)); };
    std::thread a(writer, Scan), b(writer, Presented);
    a.join(); b.join();
    assert(raced.counts[Scan] == 10000 && raced.counts[Presented] == 10000);
    assert(uint32_t(raced.last) == ~uint32_t(raced.last >> 32));
    puts("nmx_v3_admission_test OK");
}
