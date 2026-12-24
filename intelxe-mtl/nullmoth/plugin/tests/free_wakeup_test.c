// Host test for nvmtl_free_wakeup.h (per-display nextWakeupTime pacing policy).
// Auto-discovered by host_tests.py under intelxe-mtl/nullmoth/plugin/tests/.
#include "nvmtl_free_wakeup.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static bool near(double a, double b) { return fabs(a - b) < 1e-9; }

/* Simulate SkyLight's update loop using the wakeup answer. */
static double simulate_rate(double refresh, double work) {
    double start = 100.0;
    int updates = 0;
    for (; start < 102.0; ++updates) {
        const double done = start + work;
        const double grid = (floor(done / refresh) + 1.0) * refresh;
        const double answer = nvmtl_wake_next(grid, done, start, refresh) + NVMTL_WAKE_UPDATER_DELAY;
        start = start < answer - 1.25 * refresh ? done : fmax(answer, done);
    }
    return updates / (start - 100.0);
}

int main(void) {
    const double f120 = 1.0 / 120.0;
    const double f90 = 1.0 / 90.0;
    const double f60 = 1.0 / 60.0;

    /* Invalid / idle / edge inputs fall back cleanly to QuartzCore's grid. */
    CHECK(near(nvmtl_wake_next(0.0, 5.0, 4.999, f120), 0.0));
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 0.0, f120), 5.01));
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 4.999, 0.0), 5.01));
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 3.9, f120), 5.01));
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 5.001, f120), 5.01));
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 4.998, NAN), 5.01));

    /* On-time frame: wakes at min(due, grid). */
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 4.998, f120), 4.998 + f120 - NVMTL_WAKE_UPDATER_DELAY));
    CHECK(near(nvmtl_wake_next(5.003, 5.0, 4.998, f120), 5.003));

    /* Slightly late frame: returns ahead so SkyLight updates immediately instead of skipping a refresh. */
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 4.991, f120), 4.991 + 1.25 * f120 + 0.001));
    CHECK(near(nvmtl_wake_next(5.01, 5.0, 4.98, f120), 5.0));
    CHECK(4.991 < nvmtl_wake_next(5.01, 5.0, 4.991, f120) + NVMTL_WAKE_UPDATER_DELAY - 1.25 * f120);

    /* startOf groups SkyLight's question with the immediately following update. */
    CHECK(near(nvmtl_wake_start_of(5.0, 4.999), 4.999));
    CHECK(near(nvmtl_wake_start_of(5.0, 4.99), 5.0));
    CHECK(near(nvmtl_wake_start_of(5.0, 0.0), 5.0));

    /* minimumFrameTime decoding across 24 MHz ARM64 ticks and 1 GHz x86_64 ns. */
    CHECK(near(nvmtl_wake_refresh_of(200000, 24e6), f120));
    CHECK(near(nvmtl_wake_refresh_of(8333333, 24e6), 0.008333333));
    CHECK(near(nvmtl_wake_refresh_of(8333333, 1e9), 0.008333333));
    CHECK(near(nvmtl_wake_refresh_of(16666667, 1e9), 0.016666667));
    CHECK(near(nvmtl_wake_refresh_of(266667, 24e6), 266667.0 / 24e6));
    CHECK(nvmtl_wake_refresh_of(0, 1e9) == 0.0);
    CHECK(nvmtl_wake_refresh_of(~(uint64_t)0, 1e9) == 0.0);
    CHECK(nvmtl_wake_refresh_of(1, 24e6) == 0.0);
    CHECK(nvmtl_wake_refresh_of(200000, 0.0) == 0.0);

    /* validHz bounds. */
    CHECK(nvmtl_wake_valid_hz(120.0));
    CHECK(nvmtl_wake_valid_hz(119.73));
    CHECK(nvmtl_wake_valid_hz(90.0));
    CHECK(nvmtl_wake_valid_hz(60.0));
    CHECK(!nvmtl_wake_valid_hz(0.0));
    CHECK(!nvmtl_wake_valid_hz(29.9));
    CHECK(!nvmtl_wake_valid_hz(240.1));
    CHECK(!nvmtl_wake_valid_hz(NAN));

    /* Multi-display pacing rates: late 9 ms work on 120 Hz still sustains >110 Hz;
     * on-time 4 ms work paces cleanly at each panel's own refresh rate. */
    CHECK(simulate_rate(f120, 0.009) > 110.0);
    CHECK(simulate_rate(f120, 0.004) < 121.5);
    CHECK(simulate_rate(f90, 0.004) < 91.5);
    CHECK(simulate_rate(f60, 0.004) < 61.5);

    /* Policy switch precedence: env > boot-arg > default ON. */
    CHECK(nvmtl_wake_policy_enabled(NULL, NULL));
    CHECK(nvmtl_wake_policy_enabled("", ""));
    CHECK(!nvmtl_wake_policy_enabled("0", "ca-free-wakeup=1"));
    CHECK(nvmtl_wake_policy_enabled("1", "ca-free-wakeup=0"));
    CHECK(!nvmtl_wake_policy_enabled(NULL, "debug=0x100 ca-free-wakeup=0 keepsyms=1"));
    CHECK(nvmtl_wake_policy_enabled(NULL, "debug=0x100 ca-free-wakeup=1 keepsyms=1"));
    /* Substring non-match must not trigger boot-arg. */
    CHECK(nvmtl_wake_policy_enabled(NULL, "my-ca-free-wakeup=0"));
    CHECK(nvmtl_wake_policy_enabled(NULL, "ca-free-wakeup=01"));

    /* Per-display table lookup, stability, and full-table graceful NULL. */
    nvmtl_wake_table tbl;
    nvmtl_wake_table_init(&tbl);
    int d1 = 0, d2 = 0, d3 = 0;
    nvmtl_wake_display *s1 = nvmtl_wake_table_find(&tbl, &d1, 2);
    nvmtl_wake_display *s2 = nvmtl_wake_table_find(&tbl, &d2, 2);
    CHECK(s1 && s2 && s1 != s2);
    CHECK(nvmtl_wake_table_find(&tbl, &d1, 2) == s1);
    CHECK(nvmtl_wake_table_find(&tbl, &d2, 2) == s2);
    CHECK(nvmtl_wake_table_find(&tbl, &d3, 2) == NULL);
    CHECK(nvmtl_wake_table_find(&tbl, NULL, 2) == NULL);

    puts("free_wakeup_test: PASS");
    return 0;
}
