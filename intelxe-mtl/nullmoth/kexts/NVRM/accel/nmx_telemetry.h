// SPDX-License-Identifier: MIT
#pragma once
#include "intelxe_telemetry_kabi.h"

struct NmxTelemetryState {
    IntelXeGpuTelemetry prev {};
};

struct NmxTelemetryOut {
    bool has_busy, has_clock, has_temp;
    uint32_t busy_pct, act_mhz;
    int32_t pkg_temp_c;
};

static inline uint32_t nmxBusyPercent(uint64_t active, uint64_t total) {
    // Find the largest percentage whose half-point was reached. Wide products
    // handle full-width deltas without a 128-bit division runtime in the kext.
    uint32_t lo = 0, hi = 100;
    while (lo < hi) {
        const uint32_t mid = (lo + hi + 1) / 2;
        if ((__uint128_t)active * 200 >= (__uint128_t)total * (2 * mid - 1)) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static inline void nmxTelemetryUpdate(NmxTelemetryState &st, const IntelXeGpuTelemetry &cur, NmxTelemetryOut &out) {
    out = {};
    out.has_busy = true;
    auto &prev = st.prev;
    if (cur.state != INTELXE_SENSORS_OK) {
        prev.engine_count = 0;
        return;
    }
    out.has_clock = (cur.valid & INTELXE_TELEM_FREQ) != 0;
    if (out.has_clock) out.act_mhz = cur.act_mhz;
    out.has_temp = (cur.valid & INTELXE_TELEM_TEMP) && cur.pkg_temp_c >= 1 && cur.pkg_temp_c <= 125;
    if (out.has_temp) out.pkg_temp_c = cur.pkg_temp_c;
    if (!(cur.valid & INTELXE_TELEM_ENGINES) || cur.engine_count > INTELXE_SENSORS_MAX_ENGINES) {
        prev.engine_count = 0;
        return;
    }
    for (uint32_t i = 0; i < cur.engine_count; ++i) {
        const auto &e = cur.engines[i];
        if (e.flags & INTELXE_SENSORS_ENGINE_STALE) continue;
        for (uint32_t j = 0; j < prev.engine_count; ++j) {
            const auto &p = prev.engines[j];
            if (e.gt_id != p.gt_id || e.engine_class != p.engine_class || e.engine_instance != p.engine_instance) continue;
            if ((p.flags & INTELXE_SENSORS_ENGINE_STALE) || e.total_ticks <= p.total_ticks || e.active_ticks < p.active_ticks) break;
            const uint32_t pct = nmxBusyPercent(e.active_ticks - p.active_ticks, e.total_ticks - p.total_ticks);
            if (pct > out.busy_pct) out.busy_pct = pct;
            break;
        }
    }
    prev = cur;
}
