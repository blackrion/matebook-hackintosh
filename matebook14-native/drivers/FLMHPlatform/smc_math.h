#ifndef FLMH_SMC_MATH_H
#define FLMH_SMC_MATH_H

#include <stdint.h>

static inline int flmh_smc_sample_fresh(uint64_t now, uint64_t sample_ns) {
    return sample_ns && now >= sample_ns && now - sample_ns <= 10000000000ULL;
}

static inline int flmh_smc_gt_fresh(uint64_t now, uint64_t sample_ns) {
    return flmh_smc_sample_fresh(now, sample_ns);
}

static inline int flmh_smc_gt_temp(uint32_t raw, int tjmax, int *valid) {
    const int ok = tjmax > 0 && raw != 0xffffffffu && (raw & 0x80000000u) != 0;
    if (valid) *valid = ok;
    if (!ok) return 0;
    int t = tjmax - (int)((raw >> 16) & 0x7fu);
    if (t < 0) t = 0;
    if (t > tjmax) t = tjmax;
    return t;
}

static inline int flmh_smc_cpu_temp(uint64_t status, uint64_t target, int *valid, int *tjmax) {
    const int tj = (int)((target >> 16) & 0xffu);
    const int ok = tj > 0 && (status & 0x80000000ULL) != 0;
    if (valid) *valid = ok;
    if (tjmax) *tjmax = tj;
    if (!ok) return 0;
    int t = tj - (int)((status >> 16) & 0x7fu);
    if (t < 0) t = 0;
    if (t > tj) t = tj;
    return t;
}

static inline uint32_t flmh_smc_rapl_delta(uint32_t cur, uint32_t prev) { return cur - prev; }

static inline int flmh_smc_rapl_interval_valid(uint32_t shift, uint64_t dt_ns) {
    return shift >= 1 && shift <= 31 && dt_ns >= 50000000ULL && dt_ns <= 15000000000ULL;
}

/* Return milliwatts.  Counter units are 1/(2^energy_shift) joule. */
static inline uint32_t flmh_smc_rapl_mw(uint32_t delta, uint32_t energy_shift, uint64_t dt_ns) {
    if (!flmh_smc_rapl_interval_valid(energy_shift, dt_ns)) return 0;
    const uint64_t unit = 1ULL << energy_shift;
    const uint64_t joule_ns = ((uint64_t)(delta >> energy_shift) * 1000000000ULL) +
        (((uint64_t)(delta & (uint32_t)(unit - 1ULL)) * 1000000000ULL) >> energy_shift);
    const uint64_t whole = joule_ns / dt_ns;
    const uint64_t rem = joule_ns % dt_ns;
    uint64_t mw = whole * 1000ULL + (rem * 1000ULL + dt_ns / 2ULL) / dt_ns;
    if (mw > 250000ULL) mw = 250000ULL;
    return (uint32_t)mw;
}

static inline int16_t flmh_smc_sp78(int celsius) {
    if (celsius < 0) celsius = 0;
    if (celsius > 127) celsius = 127;
    return (int16_t)(celsius * 256);
}

/* VirtualSMC encodeSp uses sign-magnitude, then big-endian byte order.
 * Round to nearest, ties away from zero. Saturate before setting the sign. */
static inline uint16_t flmh_smc_signed_q(int64_t scaled, uint32_t divisor) {
    uint64_t q = ((scaled < 0 ? 0ULL - (uint64_t)scaled : (uint64_t)scaled) + divisor / 2u) / divisor;
    if (q > 0x7fff) q = 0x7fff;
    return (uint16_t)(q | (scaled < 0 && q ? 0x8000 : 0));
}

static inline uint16_t flmh_smc_sp87(int32_t mw) {
    return flmh_smc_signed_q((int64_t)mw * 128, 1000);
}

static inline uint16_t flmh_smc_battery_sp78(uint32_t decikelvin) {
    return flmh_smc_signed_q(((int64_t)decikelvin * 10 - 27315) * 256, 100);
}

static inline int16_t flmh_smc_sp96(uint32_t mw) {
    if (mw > 250000u) mw = 250000u;
    uint64_t q = ((uint64_t)mw * 64ULL + 500ULL) / 1000ULL;
    if (q > 16383ULL) q = 16383ULL;
    return (int16_t)q;
}

static inline uint16_t flmh_smc_fpe2(uint32_t rpm) {
    if (rpm > 16383u) rpm = 16383u;
    return (uint16_t)(rpm * 4u);
}

/* IEEE-754 binary32 for an integer value (fan RPM on T2/MacBookPro16,1), without FPU. */
static inline uint32_t flmh_smc_flt_u32(uint32_t v) {
    if (!v) return 0;
    if (v > 16383u) v = 16383u;
    int e = 0;
    uint32_t t = v;
    while (t >= 2u) { t >>= 1; e++; }
    const uint32_t mant = (v << (23 - e)) & 0x7fffffu;
    return ((uint32_t)(e + 127) << 23) | mant;
}

/* Like fan RPM, memcpy the binary32 bits directly on x86 (little endian).
 * For integer mW the reduced denominator is odd or divides 8, so there
 * are no halfway cases at binary32 precision within the RAPL range. */
static inline uint32_t flmh_smc_flt_mw(uint32_t mw) {
    if (!mw) return 0;
    if (mw > 250000u) mw = 250000u;
    int e = 0;
    uint32_t probe = mw;
    while (probe >= 2000u) { probe /= 2u; e++; }
    while (probe < 1000u) { probe *= 2u; e--; }
    uint64_t num = (uint64_t)mw << 23;
    uint64_t den = 1000u;
    if (e >= 0) den <<= (unsigned)e;
    else num <<= (unsigned)(-e);
    uint64_t mant = (num + den / 2u) / den;
    if (mant >= (1ULL << 24)) { mant >>= 1; e++; }
    if (e < -126) return 0;
    if (e > 127) return 0x7f7fffffu;
    return ((uint32_t)(e + 127) << 23) | (uint32_t)(mant - (1ULL << 23));
}

static inline uint16_t flmh_smc_be16(uint16_t v) {
    const uint16_t u = (uint16_t)v;
    return (uint16_t)((u >> 8) | (u << 8));
}


static inline uint64_t flmh_age_ms(uint64_t now, uint64_t last) { return last && last <= now ? (now-last)/1000000ULL : ~0ULL; }
#endif
