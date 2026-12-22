// SPDX-License-Identifier: MIT
#include <cassert>
#include <cerrno>
#include <cstdio>
#include "xe_probe_checks.h"
#include "xe_probe_lrc.inc"

int main() {
	assert(xpGgttWindowOk(true, 8, 0, 0, 8));
	assert(xpGgttWindowOk(false, 8, 0, 0, 8));
	assert(xpGgttWindowOk(false, 8, 7, 5, 0));
	assert(!xpGgttWindowOk(false, 8, 7, 5, 1));
	assert(!xpGgttWindowOk(false, 8, 7, 4, 0));
	assert(!xpGgttWindowOk(false, 8, 1, 0, 0));
	assert(!xpGgttWindowOk(true, 8, 7, 8, 0));
	assert(!xpGgttWindowOk(false, 0, 1, 1, 0));

	constexpr uint32_t kb = 1024, total = 4096 * kb, base = 16 * kb, size = total - base - 36 * kb;
	assert(xpWopcmFits(false, total, base, size, size - 24 * kb));
	assert(!xpWopcmFits(false, total, base, size, size - 24 * kb + 1));
	assert(!xpWopcmFits(false, total, base, size + 4096, 320000));
	assert(xpWopcmFits(true, total, base, size + total, 320000));
	assert(!xpWopcmFits(true, total, base, size + total + 4096, 320000));
	assert(!xpWopcmFits(true, total, 0, size, 320000));
	assert(!xpWopcmFits(true, total, 0xffffc000, 0xfffff000, 320000));
	assert(!xpWopcmFits(true, total, base, size, ~0u));
	assert(xpResetConfirmed(true, 1));
	assert(!xpResetConfirmed(false, 1));
	assert(!xpResetConfirmed(true, 0));
	assert(!xpResetConfirmed(true, ~0u));
	assert(regOffsets(1270, 0) == xp_mtl_rcs_offsets);
	assert(regOffsets(1270, 3) == xp_gen12_xcs_offsets);
	assert(regOffsets(1270, 4) == xp_dg2_xcs_offsets);
	assert(regOffsets(2001, 4) == xp_xe2_rcs_offsets);
	XpReleaseGuard guard;
	guard.stalled(4);
	assert(!guard.blocks(4, true, false));
	assert(guard.blocks(4, true, true));
	assert(!guard.blocks(5, true, true));
	guard.stalled(9);
	assert(guard.blocks(4, true, false));
	assert(guard.blocks(5, true, true));
	guard.finished(EIO); // XP_STALLED remains the published result.
	assert(guard.blocks(4, true, false));
	assert(guard.blocks(5, true, true));
	assert(!guard.blocks(9, true, true));
	guard.finished(0);
	assert(!guard.blocks(4, true, false));
	assert(!guard.blocks(5, true, true));
	guard.finished(ETIMEDOUT);
	assert(guard.blocks(5, true, true));
	puts("27 checks passed");
}
