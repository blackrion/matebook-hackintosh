// SPDX-License-Identifier: BSD-2-Clause
// Pure HWP request arithmetic shared by FLMHPlatform.kext and its host test (no kernel headers).
#ifndef FLMH_HWP_MATH_H
#define FLMH_HWP_MATH_H
#include <stdint.h>

#define FLMH_HWP_PKG_CONTROL (1ULL << 42)

// XCPM writes IA32_HWP_REQUEST (0x774) with max/desired in 100 MHz ratio units (max = TURBO_RATIO_LIMIT, 45 on a
// Core Ultra 5 125H).  Hybrid P-cores count HWP performance in smaller units (Meteor Lake: 80 MHz, so their
// IA32_HWP_CAPABILITIES highest is ~56 for 4.5 GHz), which turns "4.5 GHz" into ~3.6 GHz.  This maps the request
// onto the core's own scale: max -> highest, desired scaled by the same factor.  Cores whose highest does not exceed
// the requested max (E-cores, 100 MHz units) are left alone, as are package-controlled requests.  epp in 0..255
// replaces the energy-performance preference, anything else keeps XCPM's.
static inline uint64_t flmh_hwp_rescale(uint64_t req, uint32_t highest, int epp)
{
    uint64_t nv = req;
    if (req & FLMH_HWP_PKG_CONTROL) return req;
    const uint32_t max = (uint32_t)(req >> 8) & 0xff, des = (uint32_t)(req >> 16) & 0xff;
    if (max != 0 && highest > max && highest < 0xff) {
        uint32_t d = des ? (des * highest + max / 2) / max : 0;
        if (d > highest) d = highest;
        nv = (nv & ~0xFFFF00ULL) | ((uint64_t)highest << 8) | ((uint64_t)d << 16);
    }
    if (epp >= 0 && epp <= 255) nv = (nv & ~0xFF000000ULL) | ((uint64_t)epp << 24);
    return nv;
}

// The same under package control, which is what XCPM uses on FLMH (2026-12-10 trial: every per-core request had bit 42
// set; IA32_HWP_REQUEST_PKG max 45, desired 25, EPP 128; per-core requests override only EPP and desired through the
// bit 60/61 valid flags).  A per-core field overrides the package one when its valid bit is set (59 window, 60 EPP,
// 61 desired, 62 max, 63 min), so on a core whose highest exceeds the effective max the core's own max (bit 62) and
// desired (bit 61, scaled from the per-core or the package value) are written; the package request stays XCPM's.
#define FLMH_HWP_VALID_EPP (1ULL << 60)
#define FLMH_HWP_VALID_DES (1ULL << 61)
#define FLMH_HWP_VALID_MAX (1ULL << 62)
#define FLMH_HWP_VALID_MIN (1ULL << 63)
static inline uint64_t flmh_hwp_rescale_any(uint64_t req, uint64_t pkg, uint32_t highest, int epp)
{
    if (!(req & FLMH_HWP_PKG_CONTROL)) return flmh_hwp_rescale(req, highest, epp);
    uint64_t nv = req;
    const uint32_t max = (req & FLMH_HWP_VALID_MAX) ? (uint32_t)(req >> 8) & 0xff : (uint32_t)(pkg >> 8) & 0xff;
    const uint32_t des = (req & FLMH_HWP_VALID_DES) ? (uint32_t)(req >> 16) & 0xff : (uint32_t)(pkg >> 16) & 0xff;
    if (max != 0 && highest > max && highest < 0xff) {
        nv = (nv & ~0xFF00ULL) | ((uint64_t)highest << 8) | FLMH_HWP_VALID_MAX;
        if (des) {
            uint32_t d = (des * highest + max / 2) / max;
            if (d > highest) d = highest;
            nv = (nv & ~0xFF0000ULL) | ((uint64_t)d << 16) | FLMH_HWP_VALID_DES;
        }
    }
    if (epp >= 0 && epp <= 255) nv = (nv & ~0xFF000000ULL) | ((uint64_t)epp << 24) | FLMH_HWP_VALID_EPP;
    return nv;
}

// White-Mac adaptive EPP: pick AC vs battery target (-1 keeps XCPM's own EPP) while NEVER overriding XCPM downward
// when macOS explicitly asks for efficiency (Low Power Mode / battery saver: xcpm_epp > 128) or caps frequency below turbo.
static inline int flmh_hwp_effective_epp(uint32_t xcpm_epp, int ac_online, int epp_ac, int epp_bat,
                                         uint32_t eff_max, uint32_t turbo_max)
{
    if (!turbo_max || (ac_online != 0 && ac_online != 1)) return -1;
    const int target = (ac_online == 0) ? epp_bat : epp_ac;
    if (target < 0 || target > 255) return -1;
    if (xcpm_epp > 128u && (uint32_t)target < xcpm_epp) return -1;
    if (eff_max > 0u && eff_max < turbo_max && (uint32_t)target < xcpm_epp) return -1;
    return target;
}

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
    uint64_t nv = req;
    if (max && highest > turbo_max && highest < 0xffu && min_r <= highest) {
        uint32_t smax = (max >= turbo_max) ? highest : (max * highest + turbo_max / 2u) / turbo_max;
        if (smax < min_r) smax = min_r;
        if (smax > highest) smax = highest;
        nv = (nv & ~0xFF00ULL) | ((uint64_t)smax << 8) | (pkg_ctl ? FLMH_HWP_VALID_MAX : 0ULL);
        if (des) {
            uint32_t sdes = (des * highest + turbo_max / 2u) / turbo_max;
            if (sdes < min_r) sdes = min_r;
            if (sdes > smax) sdes = smax;
            nv = (nv & ~0xFF0000ULL) | ((uint64_t)sdes << 16) | (pkg_ctl ? FLMH_HWP_VALID_DES : 0ULL);
        }
    }
    const int eff_epp = flmh_hwp_effective_epp(xcpm_epp, ac_online, epp_ac, epp_bat, max, turbo_max);
    if (eff_epp >= 0 && eff_epp <= 255) {
        nv = (nv & ~0xFF000000ULL) | ((uint64_t)eff_epp << 24) | (pkg_ctl ? FLMH_HWP_VALID_EPP : 0ULL);
    }
    return nv;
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
#endif
