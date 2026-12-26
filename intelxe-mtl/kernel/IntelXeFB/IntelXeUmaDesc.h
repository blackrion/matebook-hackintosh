#pragma once
#include "../../nullmoth/kexts/NVRM/nvrm_vram_abi.h"

namespace xeuma_desc {
using U64 = unsigned long long;

inline bool requested(bool uma, bool enabled, unsigned flags) {
    return uma && enabled && (flags & NVRM_VRAM_REQ_ALLOW_DISCRETE);
}
inline bool discrete(unsigned flags) { return flags & NVRM_VRAM_RES_DISCRETE_DESC; }
inline unsigned freeFlags(bool desc) { return desc ? NVRM_VRAM_RES_DISCRETE_DESC : 0; }
inline U64 segmentLength(U64 total, U64 offset, U64 address, U64 length) {
    if (!address || offset >= total) return 0;
    return length < total - offset ? length : total - offset;
}
inline bool current(U64 cached, U64 cookie, bool desc, const void *ap, const void *handle) {
    return ap && cookie && cached == cookie && (!desc || ap == handle);
}
inline bool ownsFlip(bool waiting, U64 expected, U64 cookie) {
    return waiting && expected == cookie;
}
inline bool reusable(U64 bytes, U64 want) { return want && bytes >= want; }
inline void moveBacking(bool &dst, bool &src) { dst = src; src = false; }

// Serialized by gNmxAsLock. Only asynchronous flips have a matching retirement.
struct RetireStats {
    U64 armed, live, late, abandoned, stale, consecutive;
    unsigned recent[8];
    void arm(unsigned sid) {
        if (sid && armed && recent[(armed - 1) % 8] == sid) ++consecutive;
        recent[armed++ % 8] = sid;
    }
    void armOnce(bool &counted, unsigned sid) {
        if (counted) return;
        counted = true;
        arm(sid);
    }
    unsigned distinct() const {
        unsigned n = 0;
        for (unsigned i = 0; i < 8; ++i) {
            if (!recent[i]) continue;
            unsigned j = 0;
            while (j < i && recent[j] != recent[i]) ++j;
            if (j == i) ++n;
        }
        return n;
    }
    void done(bool mine, bool ignored, int kind, int status) {
        if (!mine || ignored) { ++stale; return; }
        if (kind != 2) return;
        if (!status) ++live;
        else if (status == -1) ++late;
        else if (status == -2 || status == -3) ++abandoned;
    }
};
} // namespace xeuma_desc
