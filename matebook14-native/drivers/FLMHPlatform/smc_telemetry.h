#pragma once
#include "smc_math.h"

namespace telemetry {
enum Domain { PkgTemp, GtTemp, PkgPower, IaPower, GtPower, Fan0, Fan1, BatteryTemp, Count };
enum State { Unpolled, Failed, Pending, Valid, Stale };
struct Sample {
    uint64_t ageMs;
    uint32_t value;
    State state;
    bool valid() const { return state == Valid; }
};

// Single writer (ONCE thread call, or PM after drain). One aligned load per
// domain even under VirtualSMC's simple lock. 44 bits of uptime in ms, 18 bits
// of payload (max 250000 mW), 2 bits of state. Stale is derived on read.
struct Cache {
    uint64_t words[Count];
    void reset() {
        for (auto &word : words) __atomic_store_n(&word, 0, __ATOMIC_RELEASE);
    }
    void publish(Domain d, uint64_t ns, uint32_t value, State state) {
        const uint64_t word = state == Valid ?
            ((ns / 1000000ULL + 1) << 20) | (uint64_t(value) << 2) | Valid :
            (__atomic_load_n(&words[d], __ATOMIC_RELAXED) & ~3ULL) | state;
        __atomic_store_n(&words[d], word, __ATOMIC_RELEASE);
    }
    Sample read(Domain d, uint64_t now) const {
        const uint64_t word = __atomic_load_n(&words[d], __ATOMIC_ACQUIRE);
        const uint64_t stamp = word >> 20;
        const uint64_t ms = now / 1000000ULL;
        const uint64_t age = stamp && stamp - 1 <= ms ? ms - (stamp - 1) : ~0ULL;
        State state = State(word & 3);
        if (state == Valid && age > 10000) state = Stale;
        return {age, uint32_t(word >> 2) & 0x3ffffu, state};
    }
};

// SSDT-BTMP CBIS selects exactly the temperature and SMBus-only bits.
// A different contract may give SMCBatteryManager ownership of TB0T.
static inline bool batterySmBusOnly(uint64_t config) { return config == 0x00810000; }

static inline void publishBattery(Cache &cache, uint64_t now, uint64_t dk) {
    const bool ok = dk >= 2331 && dk <= 3731;
    cache.publish(BatteryTemp, now, ok ? uint32_t(dk) : 0, ok ? Valid : Failed);
}

struct EnergyBaseline {
    uint32_t counter;
    uint64_t ns;
    void update(Cache &cache, Domain d, uint64_t now, bool ok, uint32_t raw, uint32_t shift) {
        if (!ok || !shift || shift > 31) {
            ns = 0;
            cache.publish(d, now, 0, Failed);
            return;
        }
        const uint64_t dt = now - ns;
        if (ns && now >= ns && dt < 50000000ULL) return;
        if (ns && now >= ns && flmh_smc_rapl_interval_valid(shift, dt)) {
            cache.publish(d, now, flmh_smc_rapl_mw(flmh_smc_rapl_delta(raw, counter), shift, dt), Valid);
        } else {
            cache.publish(d, now, 0, Pending);
        }
        counter = raw;
        ns = now;
    }
};

static constexpr uint64_t kStaleMs = 10000ULL;
static constexpr uint64_t kFreshMaxAgeMs = 2000ULL;
static constexpr uint64_t kWakeGraceNs = 2000000000ULL;
static constexpr uint64_t kPendingFollowupNs = 100000000ULL;
static constexpr uint64_t kActiveFollowupNs = 1000000000ULL;
static constexpr uint64_t kFanRefreshNs = 1500000000ULL;
static constexpr uint64_t kSysctlSyncBudgetNs = 250000000ULL;

struct Followup {
    bool queued;
    uint64_t deadlineNs;
    bool due(uint64_t now) const { return !deadlineNs || now >= deadlineNs; }
    void finish(uint64_t sampledNs, bool pending, bool active) {
        if (schedule(pending)) {
            deadlineNs = sampledNs + kPendingFollowupNs;
        } else if (active) {
            deadlineNs = sampledNs + kActiveFollowupNs;
        } else {
            deadlineNs = 0;
        }
    }
    bool schedule(bool pending) {
        queued = pending && !queued;
        return queued;
    }
};

// Return true if any cached domain is unpolled/stale/pending or older than kFreshMaxAgeMs.
// Never treats a freshly-published Failed domain as refresh-needed (never hides real HW errors).
static inline bool sysctlNeedsRefresh(const Cache &cache, uint64_t now) {
    for (unsigned i = 0; i < Count; ++i) {
        const Sample s = cache.read(Domain(i), now);
        if (s.state == Unpolled || s.state == Stale || s.state == Pending) return true;
        if (s.state == Valid && s.ageMs > kFreshMaxAgeMs) return true;
    }
    return false;
}

static inline bool sysctlHasPending(const Cache &cache, uint64_t now) {
    for (unsigned i = 0; i < Count; ++i) {
        if (cache.read(Domain(i), now).state == Pending) return true;
    }
    return false;
}

static inline bool fanRefreshDue(uint64_t lastFanNs, uint64_t now) {
    return !lastFanNs || (now >= lastFanNs && now - lastFanNs >= kFanRefreshNs);
}

struct Refresh {
    uint64_t lastNs;
    bool request(uint64_t now, bool idle, bool needed) {
        if (!idle || !needed) return false;
        uint64_t last = __atomic_load_n(&lastNs, __ATOMIC_RELAXED);
        if (last && (now < last || now - last < 1000000000ULL)) return false;
        return __atomic_compare_exchange_n(&lastNs, &last, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    void reset() { __atomic_store_n(&lastNs, 0, __ATOMIC_RELAXED); }
};

// Bounded grace window bridging the first SMC readAccess() sweep after >10s idle
// while the just-woken worker refreshes slow/delta domains (fans, battery, RAPL).
// Never hides Unpolled/Failed/Pending, never serves while sleeping, and expires if
// the worker stalls past kWakeGraceNs without refreshing.
struct WakeGrace {
    uint64_t wakeNs;
    void noteWakeIfUnset(uint64_t now) {
        uint64_t zero = 0;
        const uint64_t stamp = now ? now : 1ULL;
        __atomic_compare_exchange_n(&wakeNs, &zero, stamp, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    void reset() { __atomic_store_n(&wakeNs, 0ULL, __ATOMIC_RELEASE); }
    bool allowStale(const Sample &s, uint64_t now, bool awake) const {
        if (!awake || s.state != Stale) return false;
        const uint64_t w = __atomic_load_n(&wakeNs, __ATOMIC_ACQUIRE);
        return w && now >= w && (now - w) <= kWakeGraceNs;
    }
};
}
