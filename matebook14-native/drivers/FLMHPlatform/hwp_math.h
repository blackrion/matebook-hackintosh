// SPDX-License-Identifier: BSD-2-Clause
// Pure HWP request arithmetic shared by FLMHPlatform.kext and its host test (no kernel headers).
#ifndef FLMH_HWP_MATH_H
#define FLMH_HWP_MATH_H
#include <stdint.h>

#define FLMH_HWP_PKG_CONTROL (1ULL << 42)
#define FLMH_HWP_VALID_EPP   (1ULL << 60)
#define FLMH_HWP_VALID_DES   (1ULL << 61)
#define FLMH_HWP_VALID_MAX   (1ULL << 62)
#define FLMH_HWP_VALID_MIN   (1ULL << 63)

// White-Mac adaptive EPP: pick AC vs battery target (-1 keeps XCPM's own EPP).
// - Never writes a redundant override when target == xcpm_epp (preserves Package Control & avoids useless WRMSR).
// - Never pushes EPP downward (more aggressive than XCPM) on E-cores (!is_pcore), in Low Power Mode / battery saver
//   (xcpm_epp > 128), under thermal/LPM frequency caps (eff_max < turbo_max), or when XCPM is idle / below full
//   turbo demand (eff_des < turbo_max).
// - Pushing EPP upward (more power-efficient, e.g. battery epp_bat > xcpm_epp) remains allowed on all cores.
static inline int flmh_hwp_effective_epp(uint32_t xcpm_epp, int ac_online, int epp_ac, int epp_bat,
                                         uint32_t eff_max, uint32_t eff_des, uint32_t turbo_max, int is_pcore)
{
    if (!turbo_max || (ac_online != 0 && ac_online != 1)) return -1;
    const int target = (ac_online == 0) ? epp_bat : epp_ac;
    if (target < 0 || target > 255) return -1;
    if ((uint32_t)target == xcpm_epp) return -1;
    if ((uint32_t)target < xcpm_epp) {
        if (!is_pcore) return -1;
        if (xcpm_epp > 128u) return -1;
        if (eff_max < turbo_max) return -1;
        if (eff_des < turbo_max) return -1;
    }
    return target;
}

// Resolve XCPM's intended local IA32_HWP_REQUEST when XCPM skips wrmsr 0x774 because its software shadow still matches
// its previous write. Without this, reading back our own prior write (with VALID_MAX/VALID_DES/VALID_EPP set) blinds
// rescaling to subsequent IA32_HWP_REQUEST_PKG updates and pins P-cores at stale desired/EPP values.
static inline uint64_t flmh_hwp_resolve_base(uint64_t v0, uint64_t *last_xcpm, uint64_t *last_written)
{
    if (*last_written && v0 == *last_written) return *last_xcpm;
    *last_xcpm = v0;
    *last_written = 0;
    return v0;
}

// XCPM owns both requests on its CPU. Wake can invalidate the enable cache
// remotely, but only the next local 0x774 read can invalidate the override.
struct FlmhHwpState {
    uint64_t lastXcpm, lastWritten;
    uint8_t enabled;

    void wake() { __atomic_store_n(&enabled, 0, __ATOMIC_RELEASE); }
    uint64_t resolve(uint64_t local) {
        return flmh_hwp_resolve_base(local, &lastXcpm, &lastWritten);
    }
    void committed(uint64_t xcpm, uint64_t applied) {
        // A captured local request is authoritative even when it happens to
        // equal our last override. Package-only calls still use resolve().
        lastXcpm = xcpm;
        lastWritten = applied != xcpm ? applied : 0;
    }
};

// Proportional P-core unit rescaling + AC/battery/LPM-aware EPP:
// XCPM writes 100 MHz ratio units where full turbo = turbo_max (MSR_TURBO_RATIO_LIMIT[7:0], 45 on 125H).
// Hybrid P-cores use smaller units (highest ~57 > 45). Scaling by highest/turbo_max restores full 4.5 GHz turbo
// when XCPM asks for max == turbo_max, while proportionally preserving intentional XCPM caps (Low Power Mode /
// thermal limits where max < turbo_max) instead of overriding them back up to highest.
static inline uint64_t flmh_hwp_rescale_scaled(uint64_t req, uint64_t pkg, uint32_t highest, uint32_t turbo_max,
                                               int ac_online, int epp_ac, int epp_bat)
{
    if (!turbo_max) return req;
    const int pkg_ctl = (req & FLMH_HWP_PKG_CONTROL) != 0;
    const uint32_t min_r = pkg_ctl ? ((req & FLMH_HWP_VALID_MIN) ? (uint32_t)(req & 0xffu) : (uint32_t)(pkg & 0xffu))
                                   : (uint32_t)(req & 0xffu);
    const uint32_t max = pkg_ctl ? ((req & FLMH_HWP_VALID_MAX) ? (uint32_t)(req >> 8) & 0xffu : (uint32_t)(pkg >> 8) & 0xffu)
                                 : (uint32_t)(req >> 8) & 0xffu;
    const uint32_t des = pkg_ctl ? ((req & FLMH_HWP_VALID_DES) ? (uint32_t)(req >> 16) & 0xffu : (uint32_t)(pkg >> 16) & 0xffu)
                                 : (uint32_t)(req >> 16) & 0xffu;
    const uint32_t xcpm_epp = pkg_ctl ? ((req & FLMH_HWP_VALID_EPP) ? (uint32_t)(req >> 24) & 0xffu : (uint32_t)(pkg >> 24) & 0xffu)
                                      : (uint32_t)(req >> 24) & 0xffu;
    const int is_pcore = highest > turbo_max && highest < 0xffu;
    uint64_t nv = req;
    if (max && is_pcore && min_r <= highest) {
        uint32_t smax = (max >= turbo_max) ? highest : (max * highest + turbo_max / 2u) / turbo_max;
        if (smax < min_r) smax = min_r;
        if (smax > highest) smax = highest;
        if (smax != max || (req & FLMH_HWP_VALID_MAX)) {
            nv = (nv & ~0xFF00ULL) | ((uint64_t)smax << 8) | (pkg_ctl ? FLMH_HWP_VALID_MAX : 0ULL);
        }
        if (des) {
            uint32_t sdes = (des * highest + turbo_max / 2u) / turbo_max;
            if (sdes < min_r) sdes = min_r;
            if (sdes > smax) sdes = smax;
            if (sdes != des || (req & FLMH_HWP_VALID_DES)) {
                nv = (nv & ~0xFF0000ULL) | ((uint64_t)sdes << 16) | (pkg_ctl ? FLMH_HWP_VALID_DES : 0ULL);
            }
        }
    }
    const int eff_epp = flmh_hwp_effective_epp(xcpm_epp, ac_online, epp_ac, epp_bat, max, des, turbo_max, is_pcore);
    if (eff_epp >= 0 && eff_epp <= 255) {
        nv = (nv & ~0xFF000000ULL) | ((uint64_t)eff_epp << 24) | (pkg_ctl ? FLMH_HWP_VALID_EPP : 0ULL);
    }
    return nv;
}

// On the package-control branch Apple can issue a local request, a package
// request, both, or neither. Its local write precedes its package write.
struct FlmhHwpPolicy {
    uint32_t highest, turbo;
    int on, ac, eppAc, eppBat;

    bool mergePcore(uint64_t raw) const {
        return on && turbo && highest > turbo && highest < 255 && (raw & FLMH_HWP_PKG_CONTROL);
    }
    uint64_t target(uint64_t raw, uint64_t pkg) const {
        if (!turbo || (!on && eppAc < 0 && eppBat < 0)) return raw;
        return flmh_hwp_rescale_scaled(raw, pkg, on ? highest : 0, turbo, ac, eppAc, eppBat);
    }
};

enum class FlmhLocalResult { Native, Merged, Unchanged };

template<class ReadPackage, class ReadLocal, class WriteLocal>
inline FlmhLocalResult flmh_hwp_local_commit(FlmhHwpState &state, const FlmhHwpPolicy &policy,
                                            uint64_t raw, uint64_t nextPkg, unsigned flags,
                                            ReadPackage readPackage, ReadLocal readLocal, WriteLocal writeLocal)
{
    if (!policy.mergePcore(raw)) {
        writeLocal(raw);
        state.committed(raw, raw);
        return FlmhLocalResult::Native;
    }
    const uint64_t pkg = (flags & 2u) ? nextPkg : readPackage();
    const uint64_t target = policy.target(raw, pkg);
    // A matching software shadow alone never proves the register survived
    // wake or another writer. Avoid the extra read for a changed target.
    const bool same = state.lastWritten == target && readLocal() == target;
    if (!same) writeLocal(target);
    state.committed(raw, target);
    return same ? FlmhLocalResult::Unchanged :
           target == raw ? FlmhLocalResult::Native : FlmhLocalResult::Merged;
}

// Package thermal & RAPL MSR helpers (pure arithmetic, shared with tests/test_flmh_platform.cpp).
// MSR_TEMPERATURE_TARGET (0x1A2) bits [23:16] = TjMax C; MSR_IA32_PACKAGE_THERM_STATUS (0x1B1) bits [22:16] = readout.
static inline int flmh_pkg_tjmax_c(uint64_t temp_target_msr)
{
    const uint32_t tj = (uint32_t)((temp_target_msr >> 16) & 0xffu);
    return (tj >= 60u && tj <= 125u) ? (int)tj : -1;
}

static inline int flmh_pkg_temp_c(uint64_t temp_target_msr, uint64_t pkg_therm_status_msr)
{
    const int tj = flmh_pkg_tjmax_c(temp_target_msr);
    if (tj < 0) return -1;
    const int delta = (int)((pkg_therm_status_msr >> 16) & 0x7fu);
    return tj - delta;
}

#define FLMH_RAPL_LOCK_BIT        (1ULL << 63)
#define FLMH_RAPL_PL1_ENABLE      (1ULL << 15)
#define FLMH_RAPL_PL1_MASK        0x7FFFULL
#define FLMH_RAPL_PL1_FIELD_MASK  (FLMH_RAPL_PL1_MASK | FLMH_RAPL_PL1_ENABLE)

static inline uint32_t flmh_rapl_unit_shift(uint64_t power_unit_msr)
{
    const uint32_t s = (uint32_t)(power_unit_msr & 0xFu);
    return s <= 12u ? s : 0u;
}

static inline uint32_t flmh_rapl_pl1_watts(uint64_t power_unit_msr, uint64_t pkg_power_limit_msr)
{
    const uint32_t s = flmh_rapl_unit_shift(power_unit_msr);
    return (uint32_t)((pkg_power_limit_msr & FLMH_RAPL_PL1_MASK) >> s);
}

static inline uint32_t flmh_rapl_pl2_watts(uint64_t power_unit_msr, uint64_t pkg_power_limit_msr)
{
    const uint32_t s = flmh_rapl_unit_shift(power_unit_msr);
    return (uint32_t)(((pkg_power_limit_msr >> 32) & FLMH_RAPL_PL1_MASK) >> s);
}

// Rewrite MSR_PKG_POWER_LIMIT (0x610) PL1 while preserving PL2, clamping, time windows, and respecting LOCK bit 63.
static inline uint64_t flmh_rapl_set_pl1(uint64_t power_unit_msr, uint64_t cur_msr, uint32_t watts,
                                         uint32_t min_w, uint32_t max_w)
{
    if (cur_msr & FLMH_RAPL_LOCK_BIT) return cur_msr;
    if (min_w > max_w) return cur_msr;
    if (watts < min_w) watts = min_w;
    if (watts > max_w) watts = max_w;
    const uint32_t s = flmh_rapl_unit_shift(power_unit_msr);
    const uint64_t raw = (uint64_t)watts << s;
    if (raw == 0 || raw > FLMH_RAPL_PL1_MASK) return cur_msr;
    return (cur_msr & ~FLMH_RAPL_PL1_MASK) | raw | FLMH_RAPL_PL1_ENABLE;
}

// Restore BIOS PL1 limit + enable bits only (bits 15:0), preserving runtime PL2, clamping, and time windows.
static inline uint64_t flmh_rapl_restore_pl1(uint64_t cur_msr, uint64_t bios_msr)
{
    if (cur_msr & FLMH_RAPL_LOCK_BIT) return cur_msr;
    if (!bios_msr) return cur_msr;
    return (cur_msr & ~FLMH_RAPL_PL1_FIELD_MASK) | (bios_msr & FLMH_RAPL_PL1_FIELD_MASK);
}

// A null request replays the committed target (or the initial boot option).
// Explicit zero restores BIOS once and suppresses later profile/wake replays.
struct FlmhPl1State {
    int committed {-1};

    template <typename Lock, typename Apply>
    int update(Lock &lock, int boot, const int *request, Apply apply) {
        lock.lock();
        const int target = request ? *request : (committed < 0 ? boot : committed);
        const int error = (request || target) ? apply(target) : 0;
        if (!error) committed = target;
        lock.unlock();
        return error;
    }
};

// MSR_PKG_CST_CONFIG_CONTROL (0xE2) read-only field decoders (Intel SDM Vol. 4).
static inline uint32_t flmh_cst_cfg_limit(uint64_t msr_e2)       { return (uint32_t)(msr_e2 & 0xFu); }
static inline uint32_t flmh_cst_cfg_locked(uint64_t msr_e2)      { return (uint32_t)((msr_e2 >> 15) & 1u); }
static inline uint32_t flmh_cst_cfg_c3_demote(uint64_t msr_e2)   { return (uint32_t)((msr_e2 >> 25) & 1u); }
static inline uint32_t flmh_cst_cfg_c1_demote(uint64_t msr_e2)   { return (uint32_t)((msr_e2 >> 26) & 1u); }
static inline uint32_t flmh_cst_cfg_c3_undemote(uint64_t msr_e2) { return (uint32_t)((msr_e2 >> 27) & 1u); }
static inline uint32_t flmh_cst_cfg_c1_undemote(uint64_t msr_e2) { return (uint32_t)((msr_e2 >> 28) & 1u); }
#endif
