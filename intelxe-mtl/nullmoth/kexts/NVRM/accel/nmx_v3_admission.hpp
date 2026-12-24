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
template<class P> inline Reason request(const P &p, bool enabled) {
    if (!enabled) return Disabled;
    if (!p.sid || !p.task || p.owner || p.descriptor) return BadRequest;
    if (p.plane) return Plane;
    if (p.cpp != 4 || (p.format != 0x42475241u && p.format != 0x52474241u)) return Format;
    return Ok;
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
    if (p.width > p.pitch / 4 || p.height > p.bytes / p.pitch) return Bounds;
    return Ok;
}
inline Reason conflict(bool bound, Reason history, bool resource) {
    if (bound) return Scan;
    if (history != Ok) return history;
    return resource ? Resource : Ok;
}
} // namespace NmxV3
