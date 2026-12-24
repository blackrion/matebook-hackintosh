// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Caller serializes transitions. No kernel pointers in the state or tickets.
struct XeUmaAuthority {
    uint64_t instance, layoutEpoch, contentEpoch, allocationBytes;
    uint32_t sid, plane, layout, phase, access, flags, leases, inFlight;
};
static_assert(sizeof(XeUmaAuthority) == 64, "UMA state");
namespace XeUma {
enum Layout : uint32_t { TILE4_SHARED = 1, LINEAR_HOST = 2 };
enum Phase : uint32_t { EMPTY, CLAIMING, ACTIVE, DRAINING, RETIRED, ISOLATED };
enum Access : uint32_t { READ = 1, WRITE = 2, PAGE_OFF = 3 };
struct Ticket { uint64_t instance, epoch, lease, content; uint32_t access; };
inline bool geometry(uint64_t width, uint64_t height, uint64_t pitch, uint64_t bytes,
                     uint64_t modifier, uint64_t offset, uint32_t cpp) {
    return !modifier && !offset && cpp == 4 && width && width <= 16384 && height && height <= 16384 &&
           bytes && !(bytes & 4095) && pitch && !(pitch & 3) && pitch <= (1u << 18) &&
           width <= pitch / cpp && height <= bytes / pitch;
}
inline bool claim(XeUmaAuthority &a, bool dgfx, uint32_t sid, Layout layout, uint64_t bytes, uint64_t id) {
    if (dgfx || !id || !sid || !bytes || (layout != TILE4_SHARED && layout != LINEAR_HOST) ||
        (a.phase != EMPTY && a.phase != RETIRED) || id <= a.instance) return false;
    a = {id, id, 1, bytes, sid, 0, layout, CLAIMING, 0, 0, 0, 0};
    return true;
}
inline bool activate(XeUmaAuthority &a, uint64_t id) {
    if (a.phase != CLAIMING || a.instance != id) return false;
    a.phase = ACTIVE;
    return true;
}
// One outstanding access per surface in V3. A reader also excludes page-off.
inline bool acquire(XeUmaAuthority &a, Ticket &live, uint64_t id, uint64_t epoch, uint64_t lease, Access access) {
    if (a.phase != ACTIVE || a.instance != id || a.layoutEpoch != epoch || a.leases || a.inFlight ||
        !lease || access < READ || access > PAGE_OFF || (access == PAGE_OFF && a.layout == LINEAR_HOST)) return false;
    a.access = access;
    a.leases = 1;
    live = {id, epoch, lease, a.contentEpoch, access};
    return true;
}
inline bool valid(const XeUmaAuthority &a, const Ticket &live, const Ticket &t) {
    return a.phase == ACTIVE && a.leases && t.instance == a.instance && t.epoch == a.layoutEpoch &&
           live.lease && live.lease == t.lease && a.access == t.access && a.contentEpoch == t.content;
}
inline bool submit(XeUmaAuthority &a, const Ticket &live, const Ticket &t) {
    if (!valid(a, live, t) || a.inFlight) return false;
    a.inFlight = 1;
    return true;
}
inline bool finish(XeUmaAuthority &a, Ticket &live, Ticket t, bool publish, bool done) {
    if (!valid(a, live, t) || (a.inFlight && !done) || (publish && (!a.inFlight || !done))) return false;
    if (publish && t.access == WRITE && !++a.contentEpoch) { a.phase = ISOLATED; return false; }
    a.inFlight = a.leases = a.access = 0;
    live = {};
    return true;
}
inline bool retire(XeUmaAuthority &a, bool dmaDone, bool tlbDone, bool timeout) {
    if (a.phase != ACTIVE && a.phase != DRAINING) return false;
    a.phase = DRAINING;
    if (a.inFlight || a.leases || !dmaDone || !tlbDone) {
        if (timeout) a.phase = ISOLATED;
        return false;
    }
    a.phase = RETIRED;
    return true;
}
}
