#pragma once
#include <stdint.h>

namespace NmxV3 {
enum Reason : unsigned {
    Ok, BadVersion, BadRelease, Disabled, BadRequest, Plane, Format, Lookup,
    Descriptor, Length, Alignment, Offset, Geometry, Bounds, FamilyLock,
    ScanLock, Scan, Presented, HistoryUnavailable, Resource, Count
};
struct Stats {
    uint64_t counts[Count], last;
    void reject(Reason r, uint32_t sid) {
        __atomic_fetch_add(&counts[r], uint64_t(1), __ATOMIC_RELAXED);
        __atomic_store_n(&last, (uint64_t(r) << 32) | sid, __ATOMIC_RELEASE);
    }
};
struct Surface {
    uint64_t trace, width, height, pitch;
    uint32_t sid, format;
    bool matches(const Surface &s) const {
        return sid && sid == s.sid && trace == s.trace && width == s.width && height == s.height &&
               pitch == s.pitch && format == s.format;
    }
};
// Caller serializes. Scan qualification is limited to the last eight objects.
// HOST exclusion must survive ring eviction. One trace per SID suffices since
// SID reuse implies the previous object is dead. Bound memory and lookup time.
struct History {
    Surface recent[8];
    unsigned next;
    struct Bucket {
        struct Entry { uint64_t trace; uint32_t sid; } entries[16];
        uint64_t overflowThrough;
        bool overflow;
        Entry *find(uint32_t sid) {
            for (auto &e : entries) if (!e.sid || e.sid == sid) return &e;
            return nullptr;
        }
    } buckets[256];
    bool contains(const Surface &s) const {
        for (const auto &e : recent) if (e.matches(s)) return true;
        return false;
    }
    void note(const Surface &s) {
        if (!s.sid || contains(s)) return;
        recent[next++ & 7] = s;
        auto &b = buckets[s.sid & 255];
        if (auto *e = b.find(s.sid)) *e = {s.trace, s.sid};
        else {
            // Fail closed only for untracked older objects in this bucket.
            b.overflow = true;
            if (b.overflowThrough < s.trace) b.overflowThrough = s.trace;
        }
    }
    Reason check(const Surface &s) {
        if (contains(s)) return Presented;
        auto &b = buckets[s.sid & 255];
        auto *e = b.find(s.sid);
        if (e) return e->sid && e->trace == s.trace ? Presented : Ok;
        return b.overflow && s.trace <= b.overflowThrough ? HistoryUnavailable : Ok;
    }
};
static constexpr uint32_t kFmtBgra = 0x42475241u; // 'BGRA' XRGB8888 (cpp=4)
static constexpr uint32_t kFmtRgba = 0x52474241u; // 'RGBA' XBGR8888 (cpp=4)
static constexpr uint32_t kFmtL10r = 0x6c313072u; // 'l10r' XRGB2101010 full-range (cpp=4)
static constexpr uint32_t kFmtW30r = 0x77333072u; // 'w30r' XR30 Apple extended-range [384..895] (cpp=4)
static constexpr uint32_t kFmtRgha = 0x52476841u; // 'RGhA' RGBA16Float FP16 (cpp=8)

// R10k is big endian with two low pad bits. It cannot be scanned as XRGB2101010.
inline bool packed10(uint32_t fmt) { return fmt == kFmtL10r || fmt == kFmtW30r; } // l10r, w30r
inline bool rgha(uint32_t fmt) { return fmt == kFmtRgha; }
inline bool primary10(bool uma, unsigned head, bool enabled, uint32_t fmt, uint64_t cpp) {
    // w30r encodes [0.0, 1.0] into [384..895] (extended wide-gamut range [-0.75, +1.25]);
    // scanning it out as full-range l10r without Display 14 plane CSC range expansion washes
    // out blacks/highlights, so w30r is strictly excluded from direct 10-bit scanout here.
    return uma && !head && enabled && cpp == 4 && fmt == kFmtL10r;
}
inline bool primaryRgha(bool uma, unsigned head, bool hdrReady, uint32_t fmt, uint64_t cpp) {
    return uma && !head && hdrReady && cpp == 8 && fmt == kFmtRgha;
}
inline bool primaryHdr(bool uma, unsigned head, bool packed10Ready, bool hdrReady, uint32_t fmt, uint64_t cpp) {
    return primary10(uma, head, packed10Ready, fmt, cpp) || primaryRgha(uma, head, hdrReady, fmt, cpp);
}
inline bool firstTile10(unsigned op, bool enabled, uint32_t fmt, uint64_t cpp, bool identity, bool layout) {
    return (op == 0 || op == 4) && identity && layout && primary10(true, 0, enabled, fmt, cpp);
}
inline bool firstTileHdr(unsigned op, bool packed10Ready, bool hdrReady, uint32_t fmt, uint64_t cpp,
                         bool identity, bool layout) {
    return (op == 0 || op == 4) && identity && layout && primaryHdr(true, 0, packed10Ready, hdrReady, fmt, cpp);
}
// Zero-geometry op 0 query (w=h=pitch=size=0, issued by nvmtl_ws_presented in NVMTLEventSync.m)
// asks only whether sid has been presented before (expects kNmxScNotPresented vs kNmxScGeometry).
inline bool isPresenceProbe(unsigned op, uint64_t size, unsigned w, unsigned h, unsigned pitch) {
    return op == 0 && !size && !w && !h && !pitch;
}
// Validate scanout op 0/1/4 geometry against the framebuffer's 4-bpp home scanout descriptor q.
// When hdrReady is false, pitch must match q.pitch bit-for-bit (zero regression for SDR/BMG).
// When hdrReady is true, also permits 8-bpp RGhA Tile4/linear pitches (>= w*8, 128B aligned),
// which the caller must then confirm against the IOSurface's actual cpp == 8 and FourCC == 'RGhA'.
inline bool scanoutGeometryOk(unsigned w, unsigned h, unsigned pitch, uint64_t size,
                              unsigned qW, unsigned qH, unsigned qPitch, bool hdrReady) {
    if (!w || !h || w != qW || h != qH || size < (uint64_t)pitch * h) return false;
    if (pitch == qPitch) return true;
    return hdrReady && pitch >= (uint64_t)w * 8ull && (pitch & 127u) == 0u && pitch <= (1u << 18);
}
// Tahoe IOAccelDisplayPipeTransaction2 dirty-bit taxonomy (verified against macOS 26.7.3 25G342 KDK
// IOAcceleratorFamily2::set_transaction_args / set_plane_gamma_table and AppleIntelICLGraphics::DecodeTransaction):
//   0x0001..0x0002: SetPlaneIOSurface / plane geometry (bit 0 = plane 0, bit 1 = plane 1)
//   0x0004..0x0008: set_plane_gamma_table(plane) (bit 2 = plane 0 gamma/linearization, bit 3 = plane 1 gamma)
//   0x0010: pipe scaler (left outside kDirtyKnownMask so unexpected scaler requests surface in unknownDirtyBits)
//   0x0020: pipe pre-gamma, 0x0040: pipe CTM, 0x0080: pipe post-gamma
//   0x0100: SetTimestamp
//   0x0200: pipe degamma/linearization VID, 0x0400: pipe post-CSC gamma VID
//   0x10000: CommitBlankingExtensions (VRR)
// Therefore other_dirty=0x101 observed in live telemetry is routine plane-0 surface (0x1) | timestamp (0x100).
static constexpr uint64_t kDirtyPlane0         = 0x00001ull;
static constexpr uint64_t kDirtyPlane1         = 0x00002ull;
static constexpr uint64_t kDirtyPlanesMask     = kDirtyPlane0 | kDirtyPlane1;
static constexpr uint64_t kDirtyPlane0Gamma    = 0x00004ull;
static constexpr uint64_t kDirtyPlane1Gamma    = 0x00008ull;
static constexpr uint64_t kDirtyPlaneGammaMask = kDirtyPlane0Gamma | kDirtyPlane1Gamma;
static constexpr uint64_t kDirtyPipePreGamma   = 0x00020ull;
static constexpr uint64_t kDirtyPipeCtm        = 0x00040ull;
static constexpr uint64_t kDirtyPipePostGamma  = 0x00080ull;
static constexpr uint64_t kDirtyTimestamp      = 0x00100ull;
static constexpr uint64_t kDirtyPipePreCscVid  = 0x00200ull;
static constexpr uint64_t kDirtyPipePostCscVid = 0x00400ull;
static constexpr uint64_t kDirtyColorMask      = kDirtyPlaneGammaMask | kDirtyPipePreGamma | kDirtyPipeCtm |
                                                 kDirtyPipePostGamma | kDirtyPipePreCscVid | kDirtyPipePostCscVid;
static constexpr uint64_t kDirtyVrr            = 0x10000ull;
static constexpr uint64_t kDirtyKnownMask      = kDirtyPlanesMask | kDirtyColorMask | kDirtyTimestamp | kDirtyVrr;
inline uint64_t unknownDirtyBits(uint64_t dirty) { return dirty & ~kDirtyKnownMask; }

// CoreDisplay::IOPPixelFormatMaskForIOSurfacePixelFormat (Tahoe 25G342) maps RGB formats to
// upper-32-bit pairs in IOAccelDisplayPipeCapabilities.PlaneArray[].PixelFormats (64-bit):
//   'BGRA' = 0x0001000100000000, 'l10r' = 0x0002000200000000, 'RGhA' = 0x0004000400000000.
static constexpr uint64_t kIopPixelFormatsLegacy = 0x00000000FFFFFFFFull;
static constexpr uint64_t kIopPixelFormatBgra    = 0x0001000100000000ull;
static constexpr uint64_t kIopPixelFormatL10r    = 0x0002000200000000ull;
static constexpr uint64_t kIopPixelFormatRgha    = 0x0004000400000000ull;
inline uint64_t iopPixelFormatMask(bool uma, bool packed10Ready, bool hdrReady) {
    if (!uma) return kIopPixelFormatsLegacy;
    uint64_t mask = kIopPixelFormatsLegacy | kIopPixelFormatBgra;
    if (packed10Ready) mask |= kIopPixelFormatL10r;
    if (hdrReady) mask |= kIopPixelFormatRgha;
    return mask;
}
inline uint64_t iopPixelFormatMask(bool uma, bool packed10Ready) {
    return iopPixelFormatMask(uma, packed10Ready, false);
}
template<class P> inline Reason requestFormat(const P &p, bool enabled, bool ten, bool hdrReady) {
    if (!enabled) return Disabled;
    if (!p.sid || !p.task || p.owner || p.descriptor) return BadRequest;
    if (p.plane) return Plane;
    if (p.cpp == 4) {
        if (p.format == kFmtBgra || p.format == kFmtRgba || (ten && packed10(p.format))) return Ok;
        return Format;
    }
    if (p.cpp == 8) {
        if (hdrReady && p.format == kFmtRgha) return Ok;
        return Format;
    }
    return Format;
}
template<class P> inline Reason requestFormat(const P &p, bool enabled, bool ten) {
    return requestFormat(p, enabled, ten, false);
}
template<class P> inline Reason request(const P &p, bool enabled) {
    return requestFormat(p, enabled, false, false);
}
template<class P> inline Reason validate(const P &p, const Surface &s, bool md, uint64_t length,
                                         uint64_t offset, uint64_t planes, uint64_t cpp) {
    if (!md) return Descriptor;
    if (length != p.bytes) return Length;
    if (p.bytes & 4095) return Alignment;
    if (offset) return Offset;
    if (planes) return Plane;
    if (cpp != p.cpp || s.format != p.format) return Format;
    if (s.sid != p.sid || s.width != p.width || s.height != p.height || s.pitch != p.pitch ||
        !p.width || !p.height || !p.pitch) return Geometry;
    if (!p.cpp || p.width > p.pitch / p.cpp || (p.pitch % p.cpp) || p.height > p.bytes / p.pitch) return Bounds;
    return Ok;
}
inline Reason conflict(bool bound, Reason history, bool resource) {
    if (bound) return Scan;
    if (history != Ok) return history;
    return resource ? Resource : Ok;
}
} // namespace NmxV3
