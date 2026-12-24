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

inline bool usesDpt(bool uma, bool tiled, uint32_t chicken) {
	return uma && tiled && !(chicken & (1u << 19));
}
inline uint32_t dptPages(uint32_t pages) { return (pages + 511) / 512; }
inline uint32_t dptSurf(uint32_t base, uint32_t offset) { return base + (offset >> 9); }

// Linux v6.16 xe_fb_pin.c, xe_pat.c: MTL CACHE_NONE (pixels) is PAT2,
// CACHE_WB (GGTT mapping of the page table) is PAT3.
template<class Run>
inline bool fillDpt(uint64_t *table, uint32_t pages, const Run *runs, uint32_t count, uint64_t base) {
	uint32_t n = 0;
	for (uint32_t i = 0; i < (count ? count : 1) && n < pages; ++i) {
		const uint64_t pa = count ? runs[i].dpa : base;
		const uint64_t len = count ? runs[i].len : pages * 4096ull;
		if (!dmaRange(pa, len)) return false;
		for (uint64_t j = 0; j < len && n < pages; j += 4096)
			table[n++] = (pa + j) | 1 | (2ull << 52);
	}
	if (!pages || n != pages) return false;
	while (n < dptPages(pages) * 512) table[n++] = 0;
	return true;
}

struct Watermarks { uint32_t reg[9]; }; // WM0..5, SAGV, SAGV_TRANS, TRANS
inline uint32_t planeBlocks(uint32_t cfg) {
	const uint32_t last = (cfg >> 16) & 4095, first = cfg & 4095;
	return last >= first ? last - first + 1 : 0;
}
// Fixed GOP timing: retain firmware latency coverage. skl_watermark.c
// Gen11+ requires another complete tile group in the DDB allocation.
inline bool computeTile4Wm(const Watermarks &linear, uint32_t width, uint32_t pitch,
                           uint32_t ht, uint32_t clockKhz, uint32_t available, Watermarks &out) {
	if (!width || !ht || !clockKhz || width * 4ull > pitch || (pitch & 127) || !(linear.reg[0] >> 31)) return false;
	const uint64_t tile = (width * 4ull * 4 + 511) / 512 + 1;
	Watermarks next = linear;
	for (unsigned i = 0; i < 9; ++i) {
		const uint32_t v = linear.reg[i];
		if (!(v >> 31)) continue;
		uint32_t lines = (v >> 14) & 8191;
		if (lines < 4) lines = 4;
		uint64_t blocks = (lines * tile + 3) / 4 + 1;
		if (blocks < (v & 4095)) blocks = v & 4095;
		if (i >= 7) {
			const uint32_t base = next.reg[i == 7 ? 6 : 0] & 4095;
			if (!base) return false;
			const uint64_t trans = (base - 1 > 2 * tile ? base - 1 : 2 * tile) + 4 + 10 + 1;
			if (blocks < trans) blocks = trans;
		}
		const uint64_t minDdb = ((lines + 3) / 4 + 1) * tile;
		const uint64_t reqDdb = (minDdb > blocks ? minDdb : blocks) + 1;
		if (blocks >= available || blocks > 4095 || reqDdb > available) return false;
		next.reg[i] = (v & ~((8191u << 14) | 4095u)) | (lines << 14) | (uint32_t)blocks;
	}
	out = next;
	return true;
}
constexpr uint32_t planeFault = 1u << 7, atsFault = 1u << 18, fifo = 1u << 31;
constexpr uint32_t hardFaults = planeFault | atsFault;
constexpr uint32_t faults = hardFaults | fifo;

// Per-frame Tile4 fault state machine:
// - Hard faults (Plane 1 / MTL ATS) latch immediately and cannot be cleared by a layout switch.
// - FIFO underruns aggregate at most once per hardware frame; advancing to a new frame only
//   clears the consecutive streak if the previous frame completed without any FIFO underrun.
struct FaultTracker {
	uint32_t streak = 0;
	uint32_t frame = 0;
	bool frameValid = false;
	bool frameFifo = false;
	uint32_t hardLatched = 0;
	bool tripped = false;

	void resetFifo() {
		streak = 0;
		frameValid = false;
		frameFifo = false;
	}
	bool latchHard(bool tiled, uint32_t status) {
		const uint32_t hard = status & hardFaults;
		if (tiled && hard) {
			hardLatched |= hard;
			tripped = true;
			return true;
		}
		return false;
	}
	bool observe(bool tiled, uint32_t status, uint32_t curFrame, uint32_t latchedHard = 0) {
		if (latchedHard & hardFaults) {
			hardLatched |= (latchedHard & hardFaults);
			tripped = true;
		}
		if (latchHard(tiled, status)) return true;
		if (!tiled) {
			resetFifo();
			return tripped;
		}
		if (!frameValid) {
			frame = curFrame;
			frameValid = true;
			frameFifo = false;
		} else if (curFrame != frame) {
			if (!frameFifo) streak = 0;
			frame = curFrame;
			frameFifo = false;
		}
		if ((status & fifo) && !frameFifo) {
			frameFifo = true;
			if (++streak >= 3) tripped = true;
		}
		return tripped;
	}
};

// EMP_AS_SDP_TL first exists on Display 14.01 (BMG).
constexpr bool hasEmpSdp(bool uma) { return !uma; }

// Serialized by fFlipLock. masked suppresses CPU delivery only (IER).
// Keep IMR clear so VBlank can consume FIFO evidence from IIR.
struct FifoGuard {
	bool masked = false, pending = false, blocked = false;
	uint32_t fifoIer(uint32_t ier) const { return masked ? ier & ~fifo : ier | fifo; }
	static uint32_t fifoImr(uint32_t imr) { return imr & ~fifo; }
	uint32_t rollbacks = 0, rearms = 0;
	bool capture(FaultTracker &tracker, bool tiled, uint32_t bits, uint32_t frame, bool vrr) {
		if (bits & fifo) {
			masked = true;
			if (vrr && !blocked && !(bits & hardFaults) && !tracker.tripped) pending = true;
		}
		if (bits & hardFaults) {
			pending = false;
			return tracker.latchHard(true, bits);
		}
		if (pending || (blocked && !rollbacks)) {
			tracker.resetFifo();
			return tracker.tripped;
		}
		return tracker.observe(tiled, bits, frame);
	}
	bool beginRollback() {
		if (!pending || blocked) return false;
		pending = false;
		blocked = true;
		return true;
	}
	bool finishRollback(bool fixed, bool tripped) {
		if (!blocked || !fixed || rollbacks) return false;
		++rollbacks;
		if (tripped || rearms >= 1) return false;
		++rearms;
		masked = false;
		return true;
	}
	bool sample(bool tripped) const {
		return masked && !pending && (!blocked || rollbacks) && !tripped;
	}
};

// Uncompressed XRGB8888. Tile4 uses 128-byte by 32-row tiles.
// Layout must be supplied by the producer, never inferred from pitch.
inline bool fits(bool tile4, uint32_t w, uint32_t h, uint32_t pitch, uint64_t size) {
	if (!w || !h || pitch < 4ull * w || (pitch & 63)) return false;
	if (tile4 && ((w & 31) || (pitch & 127))) return false;
	const uint64_t rows = tile4 ? ((uint64_t)h + 31) & ~31ull : h;
	return rows <= size / pitch;
}

// Display 14 walks DPT rows at a power-of-two stride, independently of
// the producer's tile pitch and the smaller stride allowed in PLANE_STRIDE.
inline uint32_t dptDstStrideTiles(uint32_t width) {
	if (!width || width > 16384) return 0;
	const uint32_t tiles = (width * 4u + 127u) / 128u;
	uint32_t dst = 8;
	while (dst < tiles) dst <<= 1;
	return dst;
}
inline uint32_t dptTile4Entries(uint32_t width, uint32_t height) {
	if (!height || height > 16384) return 0;
	return dptDstStrideTiles(width) * ((height + 31u) / 32u);
}
inline uint32_t tile4ScanoutStride(uint32_t width, uint32_t pitch, bool dpt) {
	if (!width || (pitch & 127) || pitch < 4ull * width) return 0;
	const uint32_t src = pitch / 128u, dst = dptDstStrideTiles(width);
	return dpt && dst < src ? dst : src;
}

// Caller supplies dptPages(dptTile4Entries(width, height)) whole pages.
template<class Run>
inline bool fillDptTiled(uint64_t *table, uint32_t width, uint32_t height, uint32_t pitch,
                         uint32_t srcPages, const Run *runs, uint32_t count, uint64_t base) {
	const uint64_t bytes = (uint64_t)srcPages << 12;
	const uint32_t entries = dptTile4Entries(width, height);
	if (!table || !entries || (count && !runs) || !fits(true, width, height, pitch, bytes)) return false;
	const uint32_t dst = dptDstStrideTiles(width), src = pitch / 128u;
	const uint32_t cols = (width * 4u + 127u) / 128u, rows = (height + 31u) / 32u;
	if (cols > src) return false;
	uint64_t covered = 0;
	for (uint32_t i = 0; i < (count ? count : 1); ++i) {
		const uint64_t pa = count ? runs[i].dpa : base;
		const uint64_t len = count ? runs[i].len : bytes;
		if (!dmaRange(pa, len) || len > ~0ull - covered) return false;
		covered += len;
	}
	if (covered < bytes) return false;

	uint32_t run = 0, out = 0;
	uint64_t off = 0;
	for (uint32_t row = 0; row < rows; ++row) {
		for (uint32_t col = 0; col < cols; ++col) {
			// Resolve any skipped source padding at the next visible tile.
			while (count && off >= runs[run].len) {
				off -= runs[run].len;
				if (++run == count) return false;
			}
			const uint64_t pa = (count ? runs[run].dpa : base) + off;
			table[out++] = pa | 1 | (2ull << 52);
			off += 4096;
		}
		for (uint32_t col = cols; col < dst; ++col) table[out++] = 0;
		off += (uint64_t)(src - cols) << 12;
	}
	while (out < dptPages(entries) * 512) table[out++] = 0;
	return true;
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
