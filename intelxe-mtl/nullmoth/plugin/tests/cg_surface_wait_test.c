// Host test for nvmtl_cg_surface_wait.h (CoreGraphics/QuartzCore IOSurface CPU sync policy).
// Auto-discovered by host_tests.py under intelxe-mtl/nullmoth/plugin/tests/.
#include "nvmtl_cg_surface_wait.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void) {
    /* Knob & WindowServer gating. */
    CHECK(nvmtl_cg_surface_wait_enabled(NULL, false));
    CHECK(nvmtl_cg_surface_wait_enabled("", false));
    CHECK(nvmtl_cg_surface_wait_enabled("1", false));
    CHECK(!nvmtl_cg_surface_wait_enabled("0", false));
    CHECK(!nvmtl_cg_surface_wait_enabled(NULL, true));
    CHECK(!nvmtl_cg_surface_wait_enabled("1", true));

    /* Caller image matching. */
    CHECK(nvmtl_cg_surface_wait_caller_path("/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore"));
    CHECK(!nvmtl_cg_surface_wait_caller_path("/System/Library/Frameworks/Metal.framework/Versions/A/Metal"));
    CHECK(!nvmtl_cg_surface_wait_caller_path("/Applications/Preview.app/Contents/MacOS/Preview"));
    CHECK(!nvmtl_cg_surface_wait_caller_path(NULL));

    /* Decision matrix:
     * - Unprotected folded write from QuartzCore in an app -> MUST wait for completion.
     * - Protected (_vramOn) write or no surface write -> stays scheduled-only (zero 120 Hz stall).
     * - WindowServer -> never upgrades.
     * - Non-QuartzCore caller (game/app own Metal queue) -> never upgrades.
     * - NVMTL_CG_SURFACE_WAIT=0 -> disabled. */
    CHECK(nvmtl_cg_surface_needs_wait(true, false, true, NULL));
    CHECK(nvmtl_cg_surface_needs_wait(true, false, true, "1"));
    CHECK(!nvmtl_cg_surface_needs_wait(false, false, true, NULL));
    CHECK(!nvmtl_cg_surface_needs_wait(true, true, true, NULL));
    CHECK(!nvmtl_cg_surface_needs_wait(true, false, false, NULL));
    CHECK(!nvmtl_cg_surface_needs_wait(true, false, true, "0"));

    puts("cg_surface_wait_test: PASS");
    return 0;
}
