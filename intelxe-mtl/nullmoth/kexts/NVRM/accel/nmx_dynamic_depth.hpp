// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "nmx_pacing.hpp"

namespace NmxPacing {

// 0/1 are the original serial modes. 2 keeps its unconditional extra slot.
static constexpr int kAdaptiveDepth = 3;
static constexpr unsigned kRecoveryFrames = 3;

static inline bool adaptive(int mode, bool uma, unsigned head) {
    return mode == kAdaptiveDepth && uma && !head;
}

static inline bool canQueue(int mode, bool uma, unsigned head, bool grant, bool queued) {
    return !queued && (mode == 2 || (adaptive(mode, uma, head) && grant));
}

// Publish the old front (high half) and the one transaction allowed to
// finish early (low half) together. Only gNmxAsLock holders write the word.
// Consuming or revoking a slot must leave the old-front write guard intact.
struct Admission {
    uint64_t word;
    void publish(unsigned front, unsigned armed) {
        __atomic_store_n(&word, (uint64_t(front) << 32) | armed, __ATOMIC_RELEASE);
    }
    uint64_t snapshot() const { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
    unsigned grant() const { return unsigned(snapshot()); }
    bool protects(unsigned sid) const { return sid && unsigned(snapshot() >> 32) == sid; }
    bool accepts(unsigned sid) const {
        const uint64_t s = snapshot();
        return sid && unsigned(s) && sid != unsigned(s) && sid != unsigned(s >> 32);
    }
    bool consume() {
        const uint64_t s = snapshot();
        if (!unsigned(s)) return false;
        publish(unsigned(s >> 32), 0);
        return true;
    }
    void retire() { publish(0, 0); }
};

// Primary-head policy. Serialized by gNmxAsLock. The family checks an
// independently published one-frame grant, never these mutable fields.
struct DynamicDepth {
    unsigned front, previous, onTime;
    bool deep, twoSurfaces;
    uint64_t promotions, demotions, grants, queued, reuseWaits, reuseTimeouts;

    void shallow() {
        if (deep) ++demotions;
        deep = false;
        onTime = 0;
    }
    void reset() {
        shallow();
        front = previous = 0;
        twoSurfaces = false;
    }
    void reuse() {
        ++reuseWaits;
        twoSurfaces = true;
        shallow();
    }
    // Called only after a real flip has been accepted. With two rotating
    // surfaces the producer can request the old front back. After one
    // guarded reuse, wait for evidence of a third surface before retrying.
    bool arm(unsigned sid, const ProducerWindow &p, bool eligible) {
        if (!eligible || !p.interactive() || !sid || sid == front) {
            shallow();
            return false;
        }
        if (!front) return false;
        if (twoSurfaces && previous && previous != front && sid != previous) twoSurfaces = false;
        // Hysteresis for the remaining heavy frames of a burst. Cheap frames
        // never get an extra slot, including during the recovery streak.
        const bool pressure = p.pressured();
        const bool recovering = deep && p.matched() && p.settled - p.marked >= p.period * 3 / 4;
        if (twoSurfaces || (!pressure && !recovering)) return false;
        if (!deep) ++promotions;
        deep = true;
        if (pressure) onTime = 0;
        ++grants;
        return true;
    }
    // Only a matching successful VBL may advance front. A ready-on-entry
    // frame also drains the burst. Never keep admitting cheap frames merely
    // because a previous frame was late.
    void live(unsigned sid, bool timely) {
        previous = front;
        front = sid;
        if (!deep) return;
        onTime = timely ? onTime + 1 : 0;
        if (onTime >= kRecoveryFrames) shallow();
    }
};

} // namespace NmxPacing
