// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include "xe_platform.h"

static inline bool xeHasClflushopt(uint32_t maxLeaf, uint32_t leaf7Ebx) {
	return maxLeaf >= 7 && (leaf7Ebx & (1u << 23));
}

static inline bool xeUseBoClflushopt(const XePlatformDesc *plat, bool supported) {
	return plat && !plat->isDgfx && plat->platform == XE_METEORLAKE && supported;
}

// Use the inclusive last line so rounding up and stepping past it cannot wrap.
template<typename Visit>
static inline bool xeVisitBoLines(uintptr_t start, size_t len, Visit visit) {
	if (!start || !len || len - 1 > ~uintptr_t(0) - start) return false;
	constexpr uintptr_t mask = ~uintptr_t(63);
	const uintptr_t last = (start + (len - 1)) & mask;
	for (uintptr_t line = start & mask; ; line += 64) {
		visit(line);
		if (line == last) return true;
	}
}
