// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors. All rights reserved.
// Per-display CAWindowServerDisplay -nextWakeupTime pacing policy, adapted from
// sqlsec/Snapdragon-Hackintosh X1EFreeWakeup.hpp (commits d26a3e9, febb885;
// originally from UniXNU NativeAdrenoMetalPlugin.mm) to pure C11 so both the
// NVMTLDriver Objective-C plugin and C host unit tests share the exact logic.
#ifndef NVMTL_FREE_WAKEUP_H
#define NVMTL_FREE_WAKEUP_H

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define NVMTL_WAKE_UPDATER_DELAY 0.0005  /* SkyLight adds 0.5 ms to every wakeup answer */
#define NVMTL_WAKE_IDLE_S        1.0     /* no update for this long: keep QuartzCore's grid */
#define NVMTL_WAKE_SAME_UPDATE_S 0.003   /* SkyLight's question belongs to the update right after it */
#define NVMTL_WAKE_MAX_DISPLAYS  16u

static inline bool nvmtl_wake_valid_hz(double hz) {
    return isfinite(hz) && hz >= 30.0 && hz <= 240.0;
}

/* -minimumFrameTime returns the display's shortest frame interval in host ticks
 * (1 GHz ns on x86_64, 24 MHz ticks on Apple Silicon) or nanoseconds. Both
 * scales are unambiguous in the 30..240 Hz range. */
static inline double nvmtl_wake_refresh_of(uint64_t frame, double ticks_per_second) {
    const double units[2] = { ticks_per_second, 1e9 };
    if (!frame) return 0.0;
    for (unsigned i = 0; i < 2; i++) {
        const double unit = units[i];
        if (unit > 0.0 && isfinite(unit)) {
            const double hz = unit / (double)frame;
            if (nvmtl_wake_valid_hz(hz)) return (double)frame / unit;
        }
    }
    return 0.0;
}

/* QuartzCore answers "the last VBL plus one refresh", so an update that runs a
 * little past one refresh gets pushed out by two refreshes. SkyLight only runs
 * immediately when the previous update started more than 1.25 refreshes before
 * the wakeup answer. */
static inline double nvmtl_wake_next(double grid, double now, double start, double refresh) {
    if (!(grid > 0.0) || !(start > 0.0) || !(refresh > 0.0) || !isfinite(grid) || !isfinite(now) ||
        !isfinite(start) || !isfinite(refresh) || now < start || now - start > NVMTL_WAKE_IDLE_S)
        return grid;
    const double due = start + refresh - NVMTL_WAKE_UPDATER_DELAY;
    if (now < due) return due < grid ? due : grid;
    const double ahead = start + 1.25 * refresh + 0.001;
    return now > ahead ? now : ahead;
}

static inline double nvmtl_wake_start_of(double now, double asked) {
    return asked > 0.0 && now >= asked && now - asked < NVMTL_WAKE_SAME_UPDATE_S ? asked : now;
}

/* Search kern.bootargs for an exact whitespace-delimited token. */
static inline bool nvmtl_wake_bootarg_has(const char *bootargs, const char *token) {
    if (!bootargs || !token || !*token) return false;
    const size_t tlen = strlen(token);
    const char *p = bootargs;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (!*p) break;
        const char *q = p;
        while (*q && *q != ' ' && *q != '\t' && *q != '\n' && *q != '\r') q++;
        if ((size_t)(q - p) == tlen && memcmp(p, token, tlen) == 0) return true;
        p = q;
    }
    return false;
}

/* Policy switch:
 * 1. Explicit NVMTL_FREE_WAKEUP=0/1 wins.
 * 2. Else explicit ca-free-wakeup=0/1 in kern.bootargs wins.
 * 3. Default: ON (1) for WindowServer, with root-owned kill-switch file
 *    /Library/GPUBundles/NVMTLDriver.nofreewakeup for live A/B toggle. */
static inline bool nvmtl_wake_policy_enabled(const char *env_val, const char *bootargs) {
    if (env_val && *env_val) {
        if (env_val[0] == '0') return false;
        if (env_val[0] == '1') return true;
    }
    if (nvmtl_wake_bootarg_has(bootargs, "ca-free-wakeup=0")) return false;
    if (nvmtl_wake_bootarg_has(bootargs, "ca-free-wakeup=1")) return true;
    return true;
}

typedef struct {
    _Atomic uintptr_t owner;
    _Atomic double asked;
    _Atomic double began;
    _Atomic double sampled;
    _Atomic double refresh;
    _Atomic uint64_t frame;
} nvmtl_wake_display;

typedef struct {
    nvmtl_wake_display slots[NVMTL_WAKE_MAX_DISPLAYS];
} nvmtl_wake_table;

static inline void nvmtl_wake_table_init(nvmtl_wake_table *t) {
    for (unsigned i = 0; i < NVMTL_WAKE_MAX_DISPLAYS; i++) {
        atomic_init(&t->slots[i].owner, (uintptr_t)0);
        atomic_init(&t->slots[i].asked, 0.0);
        atomic_init(&t->slots[i].began, 0.0);
        atomic_init(&t->slots[i].sampled, 0.0);
        atomic_init(&t->slots[i].refresh, 0.0);
        atomic_init(&t->slots[i].frame, ~(uint64_t)0);
    }
}

static inline nvmtl_wake_display *nvmtl_wake_table_find(nvmtl_wake_table *t, const void *object, unsigned count) {
    const uintptr_t key = (uintptr_t)object;
    if (!t || !key) return NULL;
    if (count > NVMTL_WAKE_MAX_DISPLAYS) count = NVMTL_WAKE_MAX_DISPLAYS;
    for (unsigned i = 0; i < count; i++) {
        nvmtl_wake_display *slot = &t->slots[i];
        uintptr_t owner = atomic_load_explicit(&slot->owner, memory_order_acquire);
        if (owner == key) return slot;
        if (!owner && (atomic_compare_exchange_strong_explicit(
                           &slot->owner, &owner, key, memory_order_acq_rel, memory_order_acquire) ||
                       owner == key))
            return slot;
    }
    return NULL;
}

#endif /* NVMTL_FREE_WAKEUP_H */
