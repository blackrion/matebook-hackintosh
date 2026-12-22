// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Cold-boot integrated GSM can contain uninitialized DRAM outside the GOP mappings.
static inline bool xpGgttWindowOk(bool dgfx, uint32_t n, uint32_t diff, uint32_t invalidHigh,
                                  uint32_t validPresent) {
	return diff == 0 || (!dgfx && n > 0 && validPresent == 0 && invalidHigh > n / 2);
}

// xe_wopcm.c __check_layout, no HuC upload. BIOS may partition up to MAX_WOPCM_SIZE.
static inline bool xpWopcmFits(bool locked, uint32_t platformBytes, uint32_t base, uint32_t size, uint32_t upload) {
	const uint32_t limit = locked ? 8u << 20 : platformBytes;
	return base >= (16u << 10) && (uint64_t)base + size + (36u << 10) <= limit &&
		(uint64_t)upload + (24u << 10) <= size;
}

// A failed MMIO read also has the MIA-in-reset bit set.
static inline bool xpResetConfirmed(bool resetCleared, uint32_t status) {
	return resetCleared && status != ~0u && (status & 1);
}

// The watchdog can report XP_STALLED even when release later returns an error.
struct XpReleaseGuard {
	bool releaseFailed = false;

	void stalled(int stage) {
		if (stage == 9) __atomic_store_n(&releaseFailed, true, __ATOMIC_RELAXED);
	}

	void finished(int error) {
		__atomic_store_n(&releaseFailed, error != 0, __ATOMIC_RELAXED);
	}

	bool blocks(int stage, bool windowSaved, bool storeStarted) const {
		return windowSaved && stage != 9 && (stage <= 3 || (stage == 4 && storeStarted) ||
			__atomic_load_n(&releaseFailed, __ATOMIC_RELAXED));
	}
};
