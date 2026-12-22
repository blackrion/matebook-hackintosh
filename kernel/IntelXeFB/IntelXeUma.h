// SPDX-License-Identifier: MIT
#pragma once
#include "../IntelXe/xe_memregion.h"

namespace intelxeuma {
inline bool display14(uint32_t gmd) { return (gmd >> 14) == (14u << 8); }

inline bool edidImageMm(const uint8_t *edid, uint32_t len, uint16_t &wMm, uint16_t &hMm) {
	if (!edid || len < 128 || !edid[21] || !edid[22]) return false;
	wMm = 10 * edid[21];
	hMm = 10 * edid[22];
	return true;
}

// DDB register ends are inclusive. Prefer unused space in slice 0, otherwise
// reserve the top of a zero-based GOP allocation and leave at least 512 blocks.
inline bool cursorDdbSplit(uint32_t planeBuf, uint32_t curBuf, uint32_t curBlocks,
                           uint32_t &newPlaneBuf, uint32_t &curDdbStart) {
	if (curBuf || !curBlocks) return false;
	const uint32_t start = planeBuf & 0xfff, end = (planeBuf >> 16) & 0xfff;
	if (end + 1ull + curBlocks <= 1024) {
		newPlaneBuf = planeBuf;
		curDdbStart = end + 1;
		return true;
	}
	if (start || end < 512 || end >= 2048 || end + 1 < curBlocks + 512ull) return false;
	newPlaneBuf = (end - curBlocks) << 16;
	curDdbStart = end + 1 - curBlocks;
	return true;
}

inline bool dmaRange(uint64_t pa, uint64_t len) {
	return len && !((pa | len) & 4095) && pa < (1ull << 46) && len <= (1ull << 46) - pa;
}
inline uint64_t displayPte(bool system, uint64_t pa, uint64_t firmwareFlags) {
	return system ? (pa | 1 | (3ull << 52)) : pa | firmwareFlags;
}

// Uncompressed XRGB8888. Tile4 uses 128-byte by 32-row tiles.
// Layout must be supplied by the producer, never inferred from pitch.
inline bool fits(bool tile4, uint32_t w, uint32_t h, uint32_t pitch, uint64_t size) {
	if (!w || !h || pitch < 4ull * w || (pitch & 63)) return false;
	if (tile4 && ((w & 31) || (pitch & 127))) return false;
	const uint64_t rows = tile4 ? ((uint64_t)h + 31) & ~31ull : h;
	return rows <= size / pitch;
}
inline uint32_t control(uint32_t ctl, bool tile4) {
	return (ctl & ~((7u << 10) | (1u << 9))) /* synchronous flips only */ | (tile4 ? 5u << 10 : 0);
}
inline uint32_t stride(uint32_t pitch, bool tile4) { return pitch / (tile4 ? 128 : 64); }

struct Surface { uint64_t dpa, phys, flags; };
template<class Read>
bool adopt(uint32_t surf, uint32_t live, uint64_t len, uint64_t bar, uint64_t bytes,
           uint32_t ggc, uint64_t reserved, uint64_t psmi, Read read, Surface &out) {
	constexpr uint64_t addr = 0x000ffffffffff000ull;
	surf &= ~4095u;
	if (psmi == ~0ull || ggc == ~0u || !len || len > (1ull << 32) - surf || live == ~0u || (live & ~4095u) != surf) return false;
	const auto st = xeStolenDecodeIgfx(ggc, reserved, bar, bytes, psmi);
	const uint64_t first = read(surf), base = first & addr;
	if (base < st.gpuBase || len > st.size || base - st.gpuBase > st.size - len ||
	    len > bytes || base > bytes - len) return false;
	// DM is required even for page zero. Uniform attributes allow exact replay on wake.
	for (uint64_t off = 0; off < len; off += 4096) {
		const uint64_t e = read(surf + (uint32_t)off);
		if ((e & 3) != 3 || e != first + off) return false;
	}
	out = {base, bar + base, first & ~addr};
	return true;
}
}
