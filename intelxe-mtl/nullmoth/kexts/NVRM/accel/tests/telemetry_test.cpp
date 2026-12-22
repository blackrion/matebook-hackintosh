// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
#include <utility>
#include "../nmx_telemetry.h"

static_assert(sizeof(IntelXeTelemetryEngine) == 24);
static_assert(sizeof(IntelXeGpuTelemetry) == 32 + 24 * INTELXE_SENSORS_MAX_ENGINES);

int main() {
    NmxTelemetryState st {};
    NmxTelemetryOut out {};
    IntelXeGpuTelemetry cur {};
    cur.version = INTELXE_TELEMETRY_KABI_VERSION;
    cur.valid = INTELXE_TELEM_FREQ | INTELXE_TELEM_ENGINES;
    cur.act_mhz = 1200;
    cur.pkg_temp_c = 52;
    cur.engine_count = 3;
    auto &e = cur.engines;
    e[0] = {0, 0, 0, 0, 90, 100};
    e[1] = {1, 0, 0, 0, 10, 100};
    e[2] = {1, 1, 0, 0, 20, 100};
    auto check = [&](uint32_t pct) {
        nmxTelemetryUpdate(st, cur, out);
        assert(out.has_busy && out.busy_pct == pct);
    };
    auto advance = [&] {
        for (uint32_t i = 0; i < cur.engine_count; ++i) e[i].total_ticks += 100;
    };
    check(0);
    assert(out.has_clock && out.act_mhz == 1200 && !out.has_temp);
    advance();
    check(0);
    advance();
    e[0].active_ticks += 100;
    check(100);
    advance();
    e[0].active_ticks += 30;
    e[1].active_ticks += 65;
    check(65);

    advance();
    e[2].active_ticks += 45;
    e[3] = {1, 0, 1, 0, 490, 500};
    ++cur.engine_count;
    std::swap(e[0], e[3]);
    std::swap(e[1], e[2]);
    check(45); // New GT, same class and instance as an existing engine.
    advance();
    e[0].active_ticks += 38;
    check(38);
    e[0].active_ticks += 10; // unchanged total
    e[1].total_ticks--;
    e[2].total_ticks++;
    e[2].active_ticks--;
    e[3].total_ticks += 100;
    e[3].active_ticks += 100;
    e[3].flags = INTELXE_SENSORS_ENGINE_STALE;
    check(0);
    advance();
    e[3].flags = 0;
    e[3].active_ticks += 100;
    check(0); // stale baseline

    cur.valid |= INTELXE_TELEM_TEMP;
    for (int t : {-1, 0, 1, 52, 125, 126, 255}) {
        cur.pkg_temp_c = t;
        check(0);
        assert(out.has_temp == (t >= 1 && t <= 125));
        assert(out.pkg_temp_c == (out.has_temp ? t : 0));
    }
    cur.pkg_temp_c = 52;
    for (auto state : {INTELXE_SENSORS_ASLEEP, INTELXE_SENSORS_NO_ANSWER}) {
        advance();
        e[0].active_ticks += 75;
        check(75);
        assert(out.has_temp && out.has_clock);
        cur.state = state;
        check(0);
        assert(!out.has_temp && !out.has_clock && !out.act_mhz);
        cur.state = INTELXE_SENSORS_OK;
        advance();
        e[0].active_ticks += 90;
        check(0);
    }
    cur.valid = 0;
    check(0);
    assert(!out.has_clock && !out.has_temp);
    cur.valid = INTELXE_TELEM_ENGINES;
    advance();
    e[0].active_ticks += 80;
    check(0);
    for (uint64_t total = 1; total <= 250; ++total)
        for (uint64_t active = 0; active <= total; ++active)
            assert(nmxBusyPercent(active, total) == (100 * active + total / 2) / total);
    assert(nmxBusyPercent(101, 100) == 100);
    assert(nmxBusyPercent(UINT64_MAX / 2, UINT64_MAX) == 50);
    puts("telemetry_test passed");
}
