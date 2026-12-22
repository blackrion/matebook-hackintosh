// SPDX-License-Identifier: MIT
#pragma once
#include "xe_memregion.h"

// Report half of physical memory in whole MiB, bounded to 1.5–8 GiB.
static inline uint64_t xeUmaBudgetBytes(uint64_t physicalBytes) {
	const uint64_t mb = physicalBytes >> 21;
	return (mb < 1536 ? 1536 : mb > 8192 ? 8192 : mb) << 20;
}

static inline bool xeFwMatches(const char *path, const char *name) {
	if (!path || !name) return false;
	const char *base = nullptr;
	for (; *path; ++path) if (*path == '/') base = path + 1;
	if (!base || !*base) return false;
	while (*base && *base == *name) { ++base; ++name; }
	return *base == *name;
}

static inline bool xeIsMtlGfx(uint32_t gfx) {
	return gfx == 1270 || gfx == 1271 || gfx == 1274;
}

// xe_hw_engine.c read_compute_fuses: before Xe2 each CCS owns a slice of the compute DSS mask.
static inline uint32_t xeComputeFuses(uint32_t gfx, uint32_t fuse4, uint64_t cDssMask, uint32_t platCcsMask) {
	if (gfx >= 2000) return ((fuse4 >> 16) & 0xf) & platCcsMask;
	if (gfx < 1250) return 0;
	const unsigned numCcs = static_cast<unsigned>(__builtin_popcount(platCcsMask));
	if (!numCcs || !cDssMask) return 0;
	if (numCcs == 1) return platCcsMask;

	const unsigned dssPerCcs = 32 / numCcs;
	const uint64_t slice = (1ull << dssPerCcs) - 1;
	uint32_t enabled = 0;
	for (uint32_t remaining = platCcsMask; remaining; remaining &= remaining - 1) {
		if (cDssMask & slice) enabled |= remaining & -remaining;
		cDssMask >>= dssPerCcs;
	}
	return enabled;
}

static inline bool xeMtlIdentity(uint32_t graphics, uint32_t media, uint32_t display) {
	auto ip = [](uint32_t g) { return (g >> 22) * 100 + ((g >> 14) & 255); };
	return xeIsMtlGfx(ip(graphics)) && ip(media) == 1300 && ip(display) == 1400;
}

static constexpr uint32_t kSlots = 4096;
static constexpr uint32_t fwG = 0x800000, adsG = 0x900000, ctG = 0x1400000, miscG = 0x1500000, lrcG = 0x1600000;
static constexpr uint32_t hwspOff = 0, targetOff = 0x1000;                             // inside misc
static constexpr uint32_t ringSize = 0x4000, lrcSize = 0x2000;                         // copy class: PPHWSP + 1 page
static constexpr uint32_t goldenOff = 0x8000, goldenRcsOff = 0xa000;
static constexpr uint32_t seqnoG = 0x1f00000;
struct XeLrcLayout {
	uint32_t pool, render, compute;
	constexpr uint32_t stride() const { return ringSize + render; }
	constexpr uint32_t end() const { return pool + kSlots * stride(); }
	constexpr uint32_t goldenCompute() const { return goldenRcsOff + render; }
	constexpr uint32_t miscBytes() const { return goldenCompute() + compute; }
};
constexpr XeLrcLayout xeLayout(uint32_t gfx) {
	return gfx < 2000 ? XeLrcLayout{0x10000000, 0xe000, 0xe000} : XeLrcLayout{0x2000000, 0x4000, 0x3000};
}
static_assert(xeLayout(2001).end() == 0xa000000 && xeLayout(1270).end() == 0x22000000, "LRC pools");
static_assert(xeLayout(1270).miscBytes() <= 0x80000, "misc before SLPC");

static inline bool xeSystemBoWC(const XePlatformDesc *d, bool requestedWC) {
	return !d->isDgfx && requestedWC;
}

static constexpr uint32_t mAdsG = 0xb000000, mEaG = 0xc500000;

// Half-open, page-rounded spans of linear firmware surfaces. Reject unknown layouts.
struct XeGopSpan {
	uint64_t start, end;
	static bool stable(uint32_t surf, uint32_t live) {
		return live != ~0u && (live & ~4095u) == (surf & ~4095u);
	}
	bool decode(uint32_t ctl, uint32_t surf, uint32_t stride, uint32_t size, uint32_t offset) {
		const uint64_t pitch = (stride & 0xfff) * 64;
		if (!pitch || (ctl & (7u << 10)) || (ctl & 3) || size == ~0u ||
			surf == ~0u || stride == ~0u || offset == ~0u) return false;
		// Display 14 extends the format through bit 23. RGB/BGR order (bit 20) preserves width.
		uint64_t cpp;
		switch ((ctl >> 23) & 0x1f) {
		case 28: cpp = 2; break; // RGB565
		case 4:                 // XRGB2101010
		case 8: cpp = 4; break; // XRGB8888
		case 12: cpp = 8; break; // XRGB16161616F
		default: return false;
		}
		const uint64_t pixels = (size & 0xffff) + 1ull + (offset & 0xffff);
		if (pixels * cpp > pitch) return false;
		start = surf & ~4095u;
		end = (start + pitch * ((size >> 16) + 1 + (offset >> 16)) + 4095) & ~4095ull;
		return end <= (1ull << 32);
	}
	bool overlaps(uint64_t lo, uint64_t hi) const { return start < hi && lo < end; }
	bool bootstrap(const XeLrcLayout &l) const {
		return overlaps(fwG, lrcG + ringSize + lrcSize) || overlaps(seqnoG, seqnoG + kSlots * 16) ||
			overlaps(l.pool, l.end());
	}
};

static inline bool xeMediaBootstrapOverlaps(const XeGopSpan &s) {
	return s.overlaps(mAdsG, mEaG + 0x3000);
}

static inline uint32_t xePtIndex(uint64_t va, unsigned level) { return (va >> (12 + 9 * level)) & 511; }
static inline uint64_t xePde(const XePlatformDesc *d, uint64_t addr) {
	// xe_vm.c pde_pat_index: cached system pages use WB (Xe-LPG 3), VRAM uses NONE (Xe2 3).
	return addr | 3 | ((d->isDgfx || d->graphicsVerx100 < 2000 ? 3ull : 2ull) << 3);
}
static inline uint64_t xeNullLeaf(const XePlatformDesc *d, int level) {
	return 3 | (1ull << 9) | (d->isDgfx ? (1ull << 11) | 16 : 24) | (level ? 128 : 0);
}
static inline uint64_t xeGgttSystemPte(uint32_t gfx, uint64_t pa, bool uc = false) {
	// xelpg_ggtt_pte_flags: XE_CACHE_WB is PAT 3 on MTL and PAT 2 on Xe2.
	const uint64_t pat = gfx >= 2000 ? (uc ? 3 : 2) : (uc ? 2 : 3);
	return pa | 1 | (pat << 52);
}

// pte_encode_pat_index: PAT0 bit 3, PAT1 bit 4, PAT2 bit 7 on a 4 KB PTE / bit 12 on a huge leaf, PAT3 62, PAT4 61
static inline uint64_t xePatBits(uint16_t pat, int level = 0) {
	uint64_t b = 0;
	if (pat & 1) b |= 1ull << 3;
	if (pat & 2) b |= 1ull << 4;
	if (pat & 4) b |= level ? 1ull << 12 : 1ull << 7;
	if (pat & 8) b |= 1ull << 62;
	if (pat & 16) b |= 1ull << 61;
	return b;
}

static inline uint64_t xeLeaf(const XePlatformDesc *d, uint64_t pa, int level, uint16_t pat, bool ro, bool local) {
	return pa | 1 | xePatBits(pat, level) | (ro ? 0 : 2) | (level ? 128 : 0) |
		(d->hasAtomicPteBit ? 1024 : 0) | (local && d->isDgfx ? 2048 : 0);
}

// xe_pat.c xelpg_pat_table and xe_mocs.c mtl_mocs_desc. Undefined rows use index 1.
static constexpr uint32_t xeMtlPat[] = {0, 4, 12, 2, 3};
static constexpr uint32_t xeMtlGlobal[] = {
	0, 0x100, 0x100, 0x10c, 0x100, 0x10c, 0x100, 0x10c,
	0x100, 0x10c, 0x100, 0x100, 0x100, 0x100, 0x104, 0x100
};
// Two L3CC entries per LNCFCMOCS register, lower index first.
static constexpr uint32_t xeMtlL3[] = {
	0xb000b0, 0x900090, 0xd000d0, 0x100010, 0x500050, 0xb000b0, 0xb000b0, 0x5000b0
};
struct XeGucImage { const uint8_t *data; uint32_t size; const char *name; };

// Walk the actual GGTT translations. A stolen surface may comprise several DSM runs.
// Unknown or inconsistent translations disable the private allocator.
static inline bool xeReserveGop(XeStolenRanges &mgr, const XeStolenIgfx &st, XeGopSpan span,
		const volatile uint64_t *gsm) {
	uint64_t first = 0, len = 0;
	for (uint64_t g = span.start; g < span.end; g += 4096) {
		const uint64_t pte = gsm[g >> 12];
		if (!(pte & 1) || pte == ~0ull) return false;
		const uint64_t addr = pte & 0x0000fffffffff000ull;
		if (!(pte & 2) && (addr < st.ioBase || addr - st.ioBase >= st.size)) continue;
		const uint64_t off = addr - ((pte & 2) ? st.gpuBase : st.ioBase);
		if (len && off != first + len) {
			if (!mgr.insert(first, len, true)) return false;
			len = 0;
		}
		if (!len) first = off;
		len += 4096;
	}
	return !len || mgr.insert(first, len, true);
}

// The entry `i` of a table that replaces huge leaf v at `level` (xe_pt's split of a huge entry): same flags, the
// address advanced by the child's span; NULL leaves stay NULL; PS stays above level 0, where PAT2 moves to bit 7.
static inline uint64_t xeLeafChild(uint64_t v, int level, uint32_t i) {
	const uint64_t addrMask = ((1ull << 52) - 1) & ~((1ull << (12 + 9 * level)) - 1);
	uint64_t flags = v & ~addrMask;
	if (level == 1) {
		flags &= ~(1ull << 7);
		if (flags & 1ull << 12) flags = (flags & ~(1ull << 12)) | 1ull << 7;
	}
	if (v & 1ull << 9) return flags;
	return ((v & addrMask) + (uint64_t)i * (1ull << (12 + 9 * (level - 1)))) | flags;
}
