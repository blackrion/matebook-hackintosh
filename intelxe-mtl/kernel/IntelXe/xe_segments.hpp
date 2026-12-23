// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace XeSegments {
inline void count(uint64_t &v) { __atomic_fetch_add(&v, 1, __ATOMIC_RELAXED); }
inline uint64_t read(const uint64_t &v) { return __atomic_load_n(&v, __ATOMIC_RELAXED); }
inline unsigned group(bool tile4, bool scanout) { return 2u * tile4 + scanout; }
enum Completion { Immediate, Wake, Race, Fallback };
inline Completion completion(bool waited, bool fallback, bool inflight) {
    return !waited ? Immediate : !fallback ? Wake : inflight ? Race : Fallback;
}
struct Histogram {
    uint64_t bins[11], maxUs;
    void add(uint64_t us) {
        static const unsigned limits[] = {32,64,128,256,512,1000,2000,4000,8333,16667};
        unsigned i = 0;
        while (i < 10 && us > limits[i]) ++i;
        count(bins[i]);
        if (us > read(maxUs)) __atomic_fetch_max(&maxUs, us, __ATOMIC_RELAXED);
    }
    void elapsed(uint64_t start, uint64_t end) { if (end >= start) add((end - start) / 1000); }
};
#ifdef XE_SEGMENT_SYSCTL
// Stream one bounded row at a time. No large kernel stack buffer or shared scratch.
struct Output {
    struct sysctl_req *req;
    int error;
    void write(const char *s, bool last = false) {
        if (!error) error = SYSCTL_OUT(req, s, strlen(s) + last);
    }
    void header() { write("us <=32,64,128,256,512,1000,2000,4000,8333,16667,over\n"); }
    void row(const char *groupName, const char *name, const Histogram &h) {
        char buf[384];
        uint64_t n = 0;
        int pos = snprintf(buf, sizeof buf, "%s.%s bins=", groupName, name);
        for (unsigned i = 0; i < 11; ++i) {
            const auto v = read(h.bins[i]); n += v;
            pos += snprintf(buf + pos, sizeof buf - (size_t)pos, "%s%llu", i ? "," : "", (unsigned long long)v);
        }
        snprintf(buf + pos, sizeof buf - (size_t)pos, " n=%llu max_us=%llu\n", (unsigned long long)n, (unsigned long long)read(h.maxUs));
        write(buf);
    }
    int finish() { write("", true); return error; }
};
#endif
}
