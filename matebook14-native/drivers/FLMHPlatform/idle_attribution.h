#pragma once
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif

namespace FlmhIdle {
constexpr uint64_t Millisecond = 1000000, Interval = 250 * Millisecond;
constexpr uint64_t Stale = 4 * Interval;
struct Sample {
    uint64_t cc6, cc7, prev_cc6, prev_cc7, stamp_ns;
    bool seen;
};

// Only the due path attempts a reservation. An interrupted writer never blocks
// the hook, and a failed MSR read still consumes the sampling interval.
struct alignas(64) Slot {
    uint64_t next, seq;
    Sample data;
    template<class Read> void poll(uint64_t now, Read read) {
        if (now < __atomic_load_n(&next, __ATOMIC_RELAXED)) return;
        uint64_t v = __atomic_load_n(&seq, __ATOMIC_RELAXED);
        if ((v & 1) || !__atomic_compare_exchange_n(&seq, &v, v + 1, false,
                                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
        if (now >= __atomic_load_n(&next, __ATOMIC_RELAXED)) {
            __atomic_store_n(&next, now + Interval, __ATOMIC_RELAXED);
            uint64_t a = 0, b = 0;
            if (read(a, b)) {
                // The first observation establishes a baseline, never a delta.
                __atomic_store_n(&data.prev_cc6, data.seen ? data.cc6 : a, __ATOMIC_RELAXED);
                __atomic_store_n(&data.prev_cc7, data.seen ? data.cc7 : b, __ATOMIC_RELAXED);
                __atomic_store_n(&data.cc6, a, __ATOMIC_RELAXED);
                __atomic_store_n(&data.cc7, b, __ATOMIC_RELAXED);
                __atomic_store_n(&data.stamp_ns, now, __ATOMIC_RELAXED);
                __atomic_store_n(&data.seen, true, __ATOMIC_RELAXED);
            }
        }
        __atomic_store_n(&seq, v + 2, __ATOMIC_RELEASE);
    }
    bool snapshot(Sample &out) const {
        for (int i = 0; i < 3; ++i) {
            const uint64_t v = __atomic_load_n(&seq, __ATOMIC_ACQUIRE);
            if (v & 1) continue;
            out = {__atomic_load_n(&data.cc6, __ATOMIC_RELAXED), __atomic_load_n(&data.cc7, __ATOMIC_RELAXED),
                   __atomic_load_n(&data.prev_cc6, __ATOMIC_RELAXED), __atomic_load_n(&data.prev_cc7, __ATOMIC_RELAXED),
                   __atomic_load_n(&data.stamp_ns, __ATOMIC_RELAXED), __atomic_load_n(&data.seen, __ATOMIC_RELAXED)};
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (v == __atomic_load_n(&seq, __ATOMIC_RELAXED)) return out.seen;
        }
        return false;
    }
};

struct Point {
    uint64_t uptime_ms, pc2, pc3, pc6, pc8, pc10, rescaled_total;
    int e2_limit, hwp_on;
};
struct Checkpoint {
    Point point;
    bool ready;
    // Each index is published exactly once.
    void publish(Point p) { point = p; __atomic_store_n(&ready, true, __ATOMIC_RELEASE); }
    bool available() const { return __atomic_load_n(&ready, __ATOMIC_ACQUIRE); }
};
struct Text {
    char *buf;
    size_t cap, used;
    template<class... Args> void add(const char *fmt, Args... args) {
        if (used + 1 >= cap) return;
        const int n = snprintf(buf + used, cap - used, fmt, args...);
        if (n > 0) used += (size_t)n < cap - used ? (size_t)n : cap - used - 1;
    }
};
using U64 = unsigned long long;
inline size_t format(char *buf, size_t cap, const Point &p, int epp, int cst, const Checkpoint *boot,
                     const Slot *slots, unsigned count, uint64_t now,
                     char *scratch = nullptr, size_t scratchCap = 0) {
    if (!cap) return 0;
    buf[0] = 0;
    unsigned seen = 0, advancing = 0, stale = 0;
#ifdef KERNEL
    char fallback[64] = {};
#else
    char fallback[1200] = {};
#endif
    char *detail = scratch ? scratch : fallback;
    const size_t detailCap = scratch ? scratchCap : sizeof(fallback);
    if (detailCap) detail[0] = 0;
    Text cpus{detail, detailCap, 0};
    for (unsigned i = 0; i < count; ++i) {
        Sample s;
        if (!slots[i].snapshot(s)) continue;
        const uint64_t age = now > s.stamp_ns ? now - s.stamp_ns : 0;
        ++seen;
        if (age >= Stale) ++stale;
        else if (s.cc6 > s.prev_cc6 || s.cc7 > s.prev_cc7) ++advancing;
        cpus.add("%sc%u:%llu/%llu@%llums", seen == 1 ? "" : " ", i, U64(s.cc6), U64(s.cc7), U64(age / Millisecond));
    }
    Text t{buf, cap, 0};
    t.add("uptime_ms=%llu pc2=%llu pc3=%llu pc6=%llu pc8=%llu pc10=%llu hwp_on=%d epp_ac=%d cst=%d "
          "seen_cpus=%u advancing_cc67_cpus=%u stale_cpus=%u\n", U64(p.uptime_ms), U64(p.pc2), U64(p.pc3),
          U64(p.pc6), U64(p.pc8), U64(p.pc10), p.hwp_on, epp, cst, seen, advancing, stale);
    const Point *prev = nullptr;
    for (unsigned i = 0; i < 6; ++i) {
        t.add("%sboot[%u]=", i ? " " : "", i);
        if (!boot[i].available()) { t.add("%s", "na"); prev = nullptr; continue; }
        const Point &b = boot[i].point;
        t.add("ms:%llu:pc2=%llu:on=%d:resc=%llu", U64(b.uptime_ms), U64(b.pc2), b.hwp_on, U64(b.rescaled_total));
        if (prev && b.uptime_ms >= prev->uptime_ms && b.pc2 >= prev->pc2 && b.pc2 != UINT64_MAX)
            t.add(":d=%llu", U64(b.pc2 - prev->pc2));
        prev = &b;
    }
    t.add("\n%s", detail);
    return t.used;
}
} // namespace FlmhIdle
