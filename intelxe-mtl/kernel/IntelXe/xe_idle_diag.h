#pragma once
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif

namespace XeIdle {
enum Domain { GT, Media, GtOnly, Engines, Count };
struct Gets {
    uint64_t value[Count];
    // Serialized writers under gFwLock, independent readers even on contention.
    void note(Domain d) { __atomic_store_n(&value[d], read(d) + 1, __ATOMIC_RELAXED); }
    uint64_t read(Domain d) const { return __atomic_load_n(&value[d], __ATOMIC_RELAXED); }
};
constexpr uint32_t Missing = ~0u;
struct Snapshot {
    bool up, suspended, refsValid, mtl;
    uint32_t refs[Count];
    uint32_t status = Missing, rc6 = Missing, mc6 = Missing, wp1 = Missing, mediaWp1 = 0;

    template<class Read> void collect(Read rd, uint32_t mediaOffset) {
        if (!up || suspended) return;
        status = rd(0x138060);
        rc6 = rd(0x138108);
        wp1 = rd(0xc60);
        if (mtl) {
            mc6 = rd(0x138048);
            mediaWp1 = rd(mediaOffset + 0xc60);
        }
    }
};
// Preserve raw hardware units and distinguish unsupported or failed reads from zero.
inline int format(char *out, size_t cap, const Snapshot &s, const Gets &gets) {
    if (!cap) return 0;
    // MTL WP1[12:9] is the C-state. GT_CORE_STATUS[2:0] == 3 also indicates C6.
    const int gt = s.status == Missing ? -1 : int(s.status & 7);
    const int render = !s.mtl || s.wp1 == Missing ? -1 : int((s.wp1 >> 9) & 15);
    const int media = !s.mtl || s.mediaWp1 == Missing || !s.mediaWp1 ? -1 : int((s.mediaWp1 >> 9) & 15);
    const int rc6 = !s.mtl || (gt < 0 && render < 0) ? -1 : int(gt == 3 || render == 6);
    const int n = snprintf(out, cap,
        "up=%u suspended=%u fw_gt=%d fw_media=%d fw_gtonly=%d media_eng=%d fw_gets=%llu/%llu/%llu/%llu "
        "gt_status=0x%x rc6_raw=0x%x mc6_raw=0x%x gt_wp1=0x%x media_wp1=0x%x gt_state=%d rc6=%d mc6=%d rc6_valid=%u mc6_valid=%u",
        unsigned(s.up), unsigned(s.suspended), s.refsValid ? int(s.refs[GT]) : -1,
        s.refsValid ? int(s.refs[Media]) : -1, s.refsValid ? int(s.refs[GtOnly]) : -1,
        s.refsValid ? int(s.refs[Engines]) : -1, (unsigned long long)gets.read(GT),
        (unsigned long long)gets.read(Media), (unsigned long long)gets.read(GtOnly),
        (unsigned long long)gets.read(Engines), s.status, s.rc6, s.mtl ? s.mc6 : Missing,
        s.wp1, s.mtl ? s.mediaWp1 : 0u, gt, rc6, media < 0 ? -1 : int(media == 6),
        unsigned(s.rc6 != Missing), unsigned(s.mtl && s.mc6 != Missing));
    return n < 0 ? 0 : (size_t)n < cap ? n : (int)cap - 1;
}
} // namespace XeIdle
