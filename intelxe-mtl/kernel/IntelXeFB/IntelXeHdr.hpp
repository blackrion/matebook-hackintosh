// SPDX-License-Identifier: MIT
// Display 14.00 (Meteor Lake) HDR / EDR / wide-color policy core.
// Pure freestanding C++ (<stdint.h> only, zero FPU, zero allocation) so the
// exact same code compiles into IntelXeFB.kext and host unit tests.
#pragma once
#include <stdint.h>

namespace xehdr {

// ─── 1. Display 14.00 Plane Pixel Formats, Tile4, DPT & Watermarks ─────────

constexpr uint32_t kFourccBgra = 0x42475241u; // 'BGRA' XRGB8888 (4 B/px, BGRX)
constexpr uint32_t kFourccRgba = 0x52474241u; // 'RGBA' XBGR8888 (4 B/px, RGBX)
constexpr uint32_t kFourccL10r = 0x6c313072u; // 'l10r' XRGB2101010 full-range (4 B/px, BGRX)
constexpr uint32_t kFourccW30r = 0x77333072u; // 'w30r' XR30 Apple extended-range [384..895] (4 B/px, BGRX)
constexpr uint32_t kFourccRgha = 0x52476841u; // 'RGhA' RGBA16F FP16 (8 B/px, RGBX)
constexpr uint32_t kFmtBgra    = kFourccBgra;
constexpr uint32_t kFmtL10r    = kFourccL10r;
constexpr uint32_t kFmtRgha    = kFourccRgha;

// Display 14.00 PLANE_CTL format and channel-order bits (skl_universal_plane_regs.h)
constexpr uint32_t kPlaneCtlFormatMask          = 0x1fu << 23;
constexpr uint32_t kPlaneCtlFormatXrgb8888      = 4u << 24;
constexpr uint32_t kPlaneCtlFormatXrgb2101010   = 2u << 24;
constexpr uint32_t kPlaneCtlFormatXrgb16161616F = 6u << 24;
constexpr uint32_t kPlaneCtlOrderRgbx           = 1u << 20;

// Display 14.00 HDR plane (planes 1..3) color control bits (skl_universal_plane_regs.h)
constexpr uint32_t kPlaneColorPlaneGammaDisable = 1u << 13;
constexpr uint32_t kPlaneColorPlaneCscEnable    = 1u << 21;

enum class PixelFormat : uint8_t {
	Unknown = 0,
	Bgra,
	Rgba,
	L10r,
	W30r,
	Rgha,
};

struct FormatInfo {
	PixelFormat kind;
	uint32_t    fourcc;
	uint32_t    cpp;             // bytes per pixel (4 or 8)
	uint32_t    bpc;             // bits per color component (8, 10, 16)
	uint32_t    planeCtlFormat;  // PLANE_CTL bits 27:23
	bool        rgbOrder;        // true -> set PLANE_CTL_ORDER_RGBX (bit 20)
	bool        floatingPoint;   // true for FP16 RGhA
	bool        extendedRange;   // true for w30r / RGhA
	bool        requiresPlaneCsc;// true for w30r (384..895 -> 0.0..1.0 range expansion)
};

inline FormatInfo describeFormat(uint32_t fourcc) {
	switch (fourcc) {
	case kFourccBgra:
		return {PixelFormat::Bgra, fourcc, 4, 8,  kPlaneCtlFormatXrgb8888,      false, false, false, false};
	case kFourccRgba:
		return {PixelFormat::Rgba, fourcc, 4, 8,  kPlaneCtlFormatXrgb8888,      true,  false, false, false};
	case kFourccL10r:
		return {PixelFormat::L10r, fourcc, 4, 10, kPlaneCtlFormatXrgb2101010,   false, false, false, false};
	case kFourccW30r:
		return {PixelFormat::W30r, fourcc, 4, 10, kPlaneCtlFormatXrgb2101010,   false, false, true,  true};
	case kFourccRgha:
		return {PixelFormat::Rgha, fourcc, 8, 16, kPlaneCtlFormatXrgb16161616F, true,  true,  true,  false};
	default:
		return {PixelFormat::Unknown, fourcc, 0, 0, 0, false, false, false, false};
	}
}

// Program PLANE_CTL format + RGBX/BGRX order bits while preserving unrelated bits.
inline bool applyPlaneCtlFormat(uint32_t ctl, uint32_t fourcc, bool w30rPlaneCscReady, uint32_t &outCtl) {
	const FormatInfo f = describeFormat(fourcc);
	if (f.kind == PixelFormat::Unknown) return false;
	if (f.requiresPlaneCsc && !w30rPlaneCscReady) return false;
	uint32_t next = (ctl & ~(kPlaneCtlFormatMask | kPlaneCtlOrderRgbx)) | f.planeCtlFormat;
	if (f.rgbOrder) next |= kPlaneCtlOrderRgbx;
	outCtl = next;
	return true;
}

// Display 14.00 HDR plane CSC registers for w30r range expansion:
// Apple 'w30r' encodes 0.0 at code 384/1023 and 1.0 at code 895/1023.
// Mapping: out = (in - 384/1023) * (1023/511)
//   preoff  = -384/1023 -> round(-384 * 4096 / 1023) = -1538 -> 13-bit 2's complement 0x19FE
//   coeff   = 1023/511 = 2.0019569... -> ILK_CSC_COEFF_FP: exp=6 (2^2 scale, bits 14:12 = 6),
//             mant = round((1023/511)/4 * 512) = round(256.25) = 256 -> (6 << 12) | (256 << 3) = 0x6800
//             (exact 2.000; 256.25 rounds to 256 in 9-bit mantissa; +/-0.1% within 10-bit step)
//   postoff = 0
struct PlaneCsc {
	uint32_t preoff[3];
	uint32_t coeff[6];
	uint32_t postoff[3];
};

inline PlaneCsc w30rRangeExpansionCsc() {
	constexpr uint32_t kPreOff = (uint32_t)(-1538) & 0x1FFFu; // -384/1023 in S0.12 = 0x19FE
	constexpr uint32_t kCoeff2 = (6u << 12) | (256u << 3);    // +2.000 in Display 14 CSC FP (exp=6, mant=256)
	return {
		{kPreOff, kPreOff, kPreOff},
		{kCoeff2 << 16, 0u, kCoeff2, 0u, 0u, kCoeff2 << 16},
		{0u, 0u, 0u},
	};
}

inline bool canScanoutW30r(bool planeCscReady) { return planeCscReady; }

// Tile4 geometry: 128-byte x 32-row (4096-byte) tiles.
// For 4 B/px: 32 pixels per tile width. For 8 B/px (RGhA FP16): 16 pixels per tile width.
inline uint32_t tile4PixelsPerTileX(uint32_t cpp) {
	return (cpp == 4 || cpp == 8) ? (128u / cpp) : 0u;
}

inline bool fitsSurface(bool tile4, uint32_t width, uint32_t height, uint32_t pitch,
                        uint32_t cpp, uint64_t sizeBytes) {
	if ((cpp != 4 && cpp != 8) || !width || width > 16384u || !height || height > 16384u) return false;
	const uint64_t minRow = (uint64_t)width * cpp;
	if (pitch < minRow || (pitch & 63u)) return false;
	const uint32_t strideUnit = tile4 ? 128u : 64u;
	if (pitch / strideUnit > 4095u) return false; // 12-bit PLANE_STRIDE register limit
	if (tile4) {
		const uint32_t pxPerTile = tile4PixelsPerTileX(cpp);
		if (!pxPerTile || (width % pxPerTile) || (pitch & 127u)) return false;
	}
	const uint64_t rows = tile4 ? (((uint64_t)height + 31ull) & ~31ull) : (uint64_t)height;
	return rows <= sizeBytes / pitch;
}

// Display 14.00 walks DPT rows at a power-of-two stride (minimum 8 tiles).
inline uint32_t dptDstStrideTiles(uint32_t width, uint32_t cpp) {
	if ((cpp != 4 && cpp != 8) || !width || width > 16384u) return 0u;
	const uint32_t tiles = (width * cpp + 127u) / 128u;
	uint32_t dst = 8u;
	while (dst < tiles) dst <<= 1;
	return dst;
}

inline uint32_t dptTile4Entries(uint32_t width, uint32_t height, uint32_t cpp) {
	if (!height || height > 16384u) return 0u;
	const uint32_t dst = dptDstStrideTiles(width, cpp);
	return dst ? dst * ((height + 31u) / 32u) : 0u;
}

inline uint32_t dptPages(uint32_t entries) { return entries ? (entries + 511u) / 512u : 0u; }

inline uint32_t tile4ScanoutStride(uint32_t width, uint32_t pitch, uint32_t cpp, bool dpt) {
	if ((cpp != 4 && cpp != 8) || !width || width > 16384u || (pitch & 127u) ||
	    pitch < (uint64_t)width * cpp) return 0u;
	const uint32_t src = pitch / 128u;
	if (src > 4095u) return 0u;
	const uint32_t dst = dptDstStrideTiles(width, cpp);
	return (dpt && dst && dst < src) ? dst : src;
}

inline uint32_t linearScanoutStride(uint32_t width, uint32_t pitch, uint32_t cpp) {
	if ((cpp != 4 && cpp != 8) || !width || width > 16384u || (pitch & 63u) ||
	    pitch < (uint64_t)width * cpp) return 0u;
	const uint32_t units = pitch / 64u;
	return units <= 4095u ? units : 0u;
}

inline bool dmaRangeValid(uint64_t pa, uint64_t len) {
	return len && !((pa | len) & 4095ull) && pa < (1ull << 46) && len <= (1ull << 46) - pa;
}

// Fill Display 14.00 Tile4 DPT for either 4 B/px (BGRA/l10r) or 8 B/px (RGhA FP16).
// PAT2 (CACHE_NONE) for display pixels, valid bit 0 set.
template<class Run>
inline bool fillDptTiled(uint64_t *table, uint32_t width, uint32_t height, uint32_t pitch,
                         uint32_t cpp, uint32_t srcPages, const Run *runs, uint32_t count, uint64_t base) {
	const uint64_t bytes = (uint64_t)srcPages << 12;
	const uint32_t entries = dptTile4Entries(width, height, cpp);
	if (!table || !entries || (count && !runs) || !fitsSurface(true, width, height, pitch, cpp, bytes)) return false;
	const uint32_t dst = dptDstStrideTiles(width, cpp);
	const uint32_t src = pitch / 128u;
	const uint32_t cols = (width * cpp + 127u) / 128u;
	const uint32_t rows = (height + 31u) / 32u;
	if (!dst || cols > src) return false;

	uint64_t covered = 0;
	for (uint32_t i = 0; i < (count ? count : 1u); ++i) {
		const uint64_t pa = count ? runs[i].dpa : base;
		const uint64_t len = count ? runs[i].len : bytes;
		if (!dmaRangeValid(pa, len) || len > ~0ull - covered) return false;
		covered += len;
	}
	if (covered < bytes) return false;

	uint32_t run = 0, out = 0;
	uint64_t off = 0;
	for (uint32_t row = 0; row < rows; ++row) {
		for (uint32_t col = 0; col < cols; ++col) {
			while (count && off >= runs[run].len) {
				off -= runs[run].len;
				if (++run == count) return false;
			}
			const uint64_t pa = (count ? runs[run].dpa : base) + off;
			table[out++] = pa | 1ull | (2ull << 52);
			off += 4096ull;
		}
		for (uint32_t col = cols; col < dst; ++col) table[out++] = 0ull;
		off += (uint64_t)(src - cols) << 12;
	}
	const uint32_t totalSlots = dptPages(entries) * 512u;
	while (out < totalSlots) table[out++] = 0ull;
	return true;
}

// Display 14.00 Tile4 watermarks for 4 B/px and 8 B/px (RGhA FP16).
// Bit-for-bit identical to intelxeuma::computeTile4Wm when cpp == 4.
struct Watermarks {
	uint32_t reg[9]; // WM0..5, SAGV, SAGV_TRANS, TRANS
};

inline bool computeTile4Wm(const Watermarks &linear, uint32_t width, uint32_t pitch, uint32_t cpp,
                           uint32_t ht, uint32_t clockKhz, uint32_t available, Watermarks &out) {
	if ((cpp != 4 && cpp != 8) || !width || width > 16384u || !ht || !clockKhz ||
	    (uint64_t)width * cpp > pitch || (pitch & 127u) || !(linear.reg[0] >> 31)) return false;
	const uint64_t tile = ((uint64_t)width * cpp * 4ull + 511ull) / 512ull + 1ull;
	Watermarks next = linear;
	for (unsigned i = 0; i < 9; ++i) {
		const uint32_t v = linear.reg[i];
		if (!(v >> 31)) continue;
		uint32_t lines = (v >> 14) & 8191u;
		if (lines < 4u) lines = 4u;
		uint64_t blocks = (lines * tile + 3ull) / 4ull + 1ull;
		const uint64_t origBlocks = v & 4095u;
		// For 8 B/px, scale the inherited 4 B/px firmware floor by 2x so transition/WM never under-provisions.
		const uint64_t scaledOrig = cpp == 8 ? origBlocks * 2ull : origBlocks;
		if (blocks < scaledOrig) blocks = scaledOrig;
		if (i >= 7) {
			const uint32_t base = next.reg[i == 7 ? 6 : 0] & 4095u;
			if (!base) return false;
			const uint64_t trans = ((uint64_t)(base - 1u) > 2ull * tile ? (uint64_t)(base - 1u) : 2ull * tile) + 4ull + 10ull + 1ull;
			if (blocks < trans) blocks = trans;
		}
		const uint64_t minDdb = ((lines + 3u) / 4u + 1ull) * tile;
		const uint64_t reqDdb = (minDdb > blocks ? minDdb : blocks) + 1ull;
		if (blocks >= available || blocks > 4095u || reqDdb > available) return false;
		next.reg[i] = (v & ~((8191u << 14) | 4095u)) | (lines << 14) | (uint32_t)blocks;
	}
	out = next;
	return true;
}

// ─── 2. Display 14.00 Pre-CSC Degamma / Linearization LUT ──────────────────

constexpr uint32_t preCscGamcIndexReg(int pipe) { return 0x4A484u + (uint32_t)pipe * 0x800u; }
constexpr uint32_t preCscGamcDataReg(int pipe)  { return 0x4A488u + (uint32_t)pipe * 0x800u; }
constexpr uint32_t gammaModeReg(int pipe)       { return 0x4A480u + (uint32_t)pipe * 0x800u; }
constexpr uint32_t palMultiSegIndexReg(int pipe){ return 0x4A408u + (uint32_t)pipe * 0x800u; }
constexpr uint32_t palMultiSegDataReg(int pipe) { return 0x4A40Cu + (uint32_t)pipe * 0x800u; }

constexpr uint32_t kPreCscGamcAutoInc        = 1u << 10; // PRE_CSC_GAMC_AUTO_INCREMENT (bit 10)
constexpr uint32_t kGammaModePreCscEnable    = 1u << 31;
constexpr uint32_t kGammaModePostCscEnable   = 1u << 30;
constexpr uint32_t kGammaMode10Bit           = 1u;
constexpr uint32_t kGammaMode12BitMultiSeg   = 3u;

// Display 14.00 (MTL) Pre-CSC degamma table: 129 core knots on [0.0, 1.0] + 2 extended knots (x=3.0, x=7.0) = 131 entries.
// PRE_CSC_GAMC_DATA entries are encoded as U3.24 fixed point (1.0 = 0x01000000, max 0x07FFFFFF = 7.99999994).
constexpr uint32_t kDegammaCoreEntries  = 129u;
constexpr uint32_t kDegammaTotalEntries = 131u;
constexpr uint32_t kDegammaOne          = 1u << 24;   // 0x01000000 (U3.24)
constexpr uint32_t kDegammaMax          = 0x07FFFFFFu; // 27-bit unsigned U3.24 max (< 8.0)

struct DegammaLut {
	uint32_t entries[kDegammaTotalEntries];
	bool     enabled;
	bool     extendedRange;
};

// Pure-integer IEEE-754 binary32 -> U3.24 fixed point (zero FPU instructions).
// Rejects NaN, Inf, negative (< -0.0), or > maxU3_24.
inline bool f32ToU3_24(uint32_t bits, uint32_t maxU3_24, uint32_t &out) {
	const uint32_t sign = bits >> 31;
	const uint32_t exp  = (bits >> 23) & 0xFFu;
	const uint32_t mant = bits & 0x7FFFFFu;
	if (exp == 0xFFu) return false; // NaN or Inf
	if (exp == 0u && mant == 0u) { out = 0u; return true; } // +0.0 or -0.0
	if (sign) return false; // negative value invalid for degamma LUT
	if (exp == 0u) { out = 0u; return true; } // positive subnormal rounds to 0
	// Value = (0x800000 | mant) * 2^(exp - 150). Scaled by 2^24 = (0x800000 | mant) * 2^(exp - 126).
	if (exp >= 130u) return false; // >= 8.0 cannot fit in U3.24
	const uint64_t sig = 0x800000ull | mant;
	uint64_t val = 0;
	if (exp >= 126u) {
		val = sig << (exp - 126u);
	} else {
		const unsigned shift = 126u - exp;
		if (shift >= 25u) val = 0;
		else val = (sig + (1ull << (shift - 1u))) >> shift;
	}
	if (val > maxU3_24) return false;
	out = (uint32_t)val;
	return true;
}

inline void packLinearDegamma(bool extendedRange, DegammaLut &out) {
	for (uint32_t i = 0; i < kDegammaCoreEntries; ++i)
		out.entries[i] = i << 17; // (i / 128) * 2^24
	out.entries[129] = extendedRange ? (3u << 24) : kDegammaOne;
	out.entries[130] = extendedRange ? (7u << 24) : kDegammaOne;
	out.enabled = true;
	out.extendedRange = extendedRange;
}

// Validate and resample an arbitrary-length CoreDisplay float32 linearization table into Display 14's 131-entry U3.24 LUT.
inline bool packDegammaFromF32(const uint32_t *f32Bits, uint32_t count, bool extendedRange, DegammaLut &out) {
	if (!f32Bits || count < 2u || count > 0x20000u) return false;
	const uint32_t maxSample = extendedRange ? kDegammaMax : kDegammaOne;
	for (uint32_t i = 0; i < count; ++i) {
		uint32_t tmp = 0;
		if (!f32ToU3_24(f32Bits[i], maxSample, tmp)) return false;
	}
	constexpr uint32_t kDenom = kDegammaCoreEntries - 1u; // 128
	for (uint32_t i = 0; i < kDegammaCoreEntries; ++i) {
		const uint64_t pos = (uint64_t)i * (count - 1u);
		const uint32_t idx = (uint32_t)(pos / kDenom);
		const uint32_t frac = (uint32_t)(pos % kDenom);
		uint32_t a = 0, b = 0;
		if (!f32ToU3_24(f32Bits[idx], maxSample, a)) return false;
		if (idx + 1u < count) {
			if (!f32ToU3_24(f32Bits[idx + 1u], maxSample, b)) return false;
		} else {
			b = a;
		}
		const int64_t diff = (int64_t)b - (int64_t)a;
		const int64_t delta = diff >= 0
			? (diff * (int64_t)frac + (int64_t)(kDenom / 2u)) / (int64_t)kDenom
			: -(((-diff) * (int64_t)frac + (int64_t)(kDenom / 2u)) / (int64_t)kDenom);
		const int64_t interp = (int64_t)a + delta;
		out.entries[i] = interp < 0 ? 0u : (interp > (int64_t)maxSample ? maxSample : (uint32_t)interp);
	}
	if (extendedRange) {
		// Preserve linear slope above 1.0 (Display 14 knots at 3.0 and 7.0) clamped to U3.24 max.
		const uint64_t endVal = out.entries[128];
		const uint64_t ext3 = endVal * 3ull;
		const uint64_t ext7 = endVal * 7ull;
		out.entries[129] = ext3 > kDegammaMax ? kDegammaMax : (uint32_t)ext3;
		out.entries[130] = ext7 > kDegammaMax ? kDegammaMax : (uint32_t)ext7;
	} else {
		out.entries[129] = out.entries[128];
		out.entries[130] = out.entries[128];
	}
	out.enabled = true;
	out.extendedRange = extendedRange;
	return true;
}

inline uint32_t applyDegammaMode(uint32_t gammaMode, const DegammaLut &lut) {
	return lut.enabled ? (gammaMode | kGammaModePreCscEnable) : (gammaMode & ~kGammaModePreCscEnable);
}

// Compute GAMMA_MODE with peaceful coexistence between POST_CSC_GAMMA_ENABLE (bit 30)
// and PRE_CSC_GAMMA_ENABLE (bit 31). Neither enable bit may clobber the other.
constexpr uint32_t kGammaModeMask = 3u;
inline uint32_t gammaModeCoexist(uint32_t bootMode, bool postGammaOn, bool degammaAllowed, const DegammaLut &degamma) {
	uint32_t gm = bootMode;
	if (postGammaOn)
		gm = (gm & ~(kGammaModePostCscEnable | kGammaModeMask)) | kGammaModePostCscEnable | kGammaMode10Bit;
	if (degammaAllowed)
		gm = applyDegammaMode(gm, degamma);
	return gm;
}

// Platform function ABI for "IntelXeFBPipeDegamma" (zero FPU, pure IEEE-754 u32 bits).
//   version == 1
//   flags bit 0 (kDegammaFlagExtended): allow extended range [0.0, <8.0)
//   count == 0: disable Pre-CSC degamma
//   count in [2, kDegammaMaxRequestEntries]: single-channel (or verified equal-RGB) float32 entries
constexpr uint32_t kDegammaMaxRequestEntries = 1024u;
constexpr uint32_t kDegammaFlagExtended      = 1u << 0;

struct DegammaRequest {
	uint32_t version;
	uint32_t flags;
	uint32_t count;
	uint32_t reserved;
	uint32_t entries[kDegammaMaxRequestEntries];
};
static_assert(sizeof(DegammaRequest) == 16u + kDegammaMaxRequestEntries * 4u, "DegammaRequest ABI");

inline bool packDegammaTable(const DegammaRequest &req, DegammaLut &out) {
	if (req.version != 1u || (req.flags & ~kDegammaFlagExtended) != 0u || req.reserved != 0u) return false;
	if (req.count == 0u) {
		for (uint32_t i = 0; i < kDegammaTotalEntries; ++i) out.entries[i] = 0u;
		out.enabled = false;
		out.extendedRange = false;
		return true;
	}
	if (req.count < 2u || req.count > kDegammaMaxRequestEntries) return false;
	return packDegammaFromF32(req.entries, req.count, (req.flags & kDegammaFlagExtended) != 0u, out);
}

// Validate a 3-channel (R, G, B) float32 degamma table against Display 14's single-channel
// PRE_CSC_GAMC hardware. Fails closed if any channel is invalid or diverges in U3.24 space.
inline bool verifySingleChannelRgbF32(const uint32_t *rBits, const uint32_t *gBits, const uint32_t *bBits,
                                      uint32_t count, bool extendedRange) {
	if (!rBits || !gBits || !bBits || count < 2u || count > kDegammaMaxRequestEntries) return false;
	const uint32_t maxSample = extendedRange ? kDegammaMax : kDegammaOne;
	for (uint32_t i = 0; i < count; ++i) {
		uint32_t ur = 0, ug = 0, ub = 0;
		if (!f32ToU3_24(rBits[i], maxSample, ur) ||
		    !f32ToU3_24(gBits[i], maxSample, ug) ||
		    !f32ToU3_24(bBits[i], maxSample, ub)) return false;
		if (ur != ug || ug != ub) return false;
	}
	return true;
}

inline bool packDegammaFromRgbF32(const uint32_t *rBits, const uint32_t *gBits, const uint32_t *bBits,
                                  uint32_t count, bool extendedRange, DegammaLut &out) {
	if (!verifySingleChannelRgbF32(rBits, gBits, bBits, count, extendedRange)) return false;
	return packDegammaFromF32(rBits, count, extendedRange, out);
}

// Write Display 14.00 Pre-CSC degamma LUT (129 core + 2 extended = 131 U3.24 entries) via auto-increment.
// Hardware quirk: write 0 to PRE_CSC_GAMC_INDEX before setting PRE_CSC_GAMC_AUTO_INCREMENT, and clear to 0 after.
template<class Wr>
inline void writeDegammaRegs(int pipe, const DegammaLut &lut, Wr wr) {
	if (pipe < 0 || pipe > 3 || !lut.enabled) return;
	const uint32_t idxReg = preCscGamcIndexReg(pipe);
	const uint32_t datReg = preCscGamcDataReg(pipe);
	wr(idxReg, 0u);
	wr(idxReg, kPreCscGamcAutoInc);
	for (uint32_t i = 0; i < kDegammaTotalEntries; ++i)
		wr(datReg, lut.entries[i] & kDegammaMax);
	wr(idxReg, 0u);
}

// ─── 3. DP 1.4 HDR10 Static Metadata SDP (CTA-861-G Type 0x87) ─────────────

// DP 1.4a §2.2.5.7.5 + Linux intel_dp_setup_hdr_metadata_infoframe_sdp:
//   HB0 = 0x00 (Non-audio InfoFrame SDP ID)
//   HB1 = 0x87 (0x80 | 0x07 = CTA-861-G Dynamic Range & Mastering InfoFrame)
//   HB2 = 0x1D (Data Byte Count - 1 = 29 -> 30 data bytes)
//   HB3 = 0x4C (0x13 << 2 = InfoFrame SDP Version 1.3)
//   DB0 = 0x01 (CTA-861-G DRM InfoFrame Version 1)
//   DB1 = 0x1A (26 = HDMI_DRM_INFOFRAME_SIZE)
//   DB2..DB27 = 26-byte CTA-861-G Static Metadata Type 1 payload
//   DB28..DB29 = 0x00, 0x00 (pad to 30 bytes)
constexpr uint8_t  kSdpHb0           = 0x00u;
constexpr uint8_t  kSdpHb1Drm        = 0x87u;
constexpr uint8_t  kSdpHb2Len30      = 0x1Du;
constexpr uint8_t  kSdpHb3Ver13      = 0x13u << 2; // 0x4C
constexpr uint8_t  kCtaDrmVersion    = 0x01u;
constexpr uint8_t  kCtaDrmPayloadLen = 26u;        // 0x1A

enum class Eotf : uint8_t {
	SdrTraditionalGamma = 0,
	HdrTraditionalGamma = 1,
	PqSt2084            = 2,
	Hlg                 = 3,
};

struct ChromaticityPoint {
	uint16_t x; // CIE 1931 x in units of 0.00002 (0..50000 = 0xC350)
	uint16_t y; // CIE 1931 y in units of 0.00002 (0..50000 = 0xC350)
};

struct ColorPrimaries {
	ChromaticityPoint primaries[3]; // SMPTE ST 2086 / CTA-861-G order: [0]=Green, [1]=Blue, [2]=Red
	ChromaticityPoint whitePoint;
};

// Standard CIE 1931 coordinates (units of 0.00002, rounded to nearest integer).
// Display P3 (D65): G(0.265, 0.690), B(0.150, 0.060), R(0.680, 0.320), W(0.3127, 0.3290)
constexpr ColorPrimaries kPrimariesDisplayP3 = {
	{{13250u, 34500u}, {7500u, 3000u}, {34000u, 16000u}},
	{15635u, 16450u},
};

// ITU-R BT.2020 (D65): G(0.170, 0.797), B(0.131, 0.046), R(0.708, 0.292), W(0.3127, 0.3290)
constexpr ColorPrimaries kPrimariesRec2020 = {
	{{8500u, 39850u}, {6550u, 2300u}, {35400u, 14600u}},
	{15635u, 16450u},
};

// sRGB / BT.709 (D65): G(0.300, 0.600), B(0.150, 0.060), R(0.640, 0.330), W(0.3127, 0.3290)
constexpr ColorPrimaries kPrimariesSrgb = {
	{{15000u, 30000u}, {7500u, 3000u}, {32000u, 16500u}},
	{15635u, 16450u},
};

// MateBook 14 2024 EDO142 OLED panel measured luminance safety bounds:
// peak10_mnit=507500 (508 nit), full_mnit=455500 (455 nit), min_mnit=4 (0.004 nit = 40 * 0.0001 cd/m^2).
struct PanelLuminanceBounds {
	uint16_t maxPeakNits;     // 10% window peak hard cap (cd/m^2)
	uint16_t maxFullNits;     // full-screen sustained hard cap (cd/m^2)
	uint16_t minLuminance10k; // minimum luminance in 0.0001 cd/m^2 units (e.g. 40 = 0.004 nit)
};

constexpr PanelLuminanceBounds kEdo142Bounds = {508u, 455u, 40u};

struct HdrMetadata {
	Eotf           eotf;
	uint8_t        metadataType;         // 0 = Static Metadata Type 1
	ColorPrimaries color;
	uint16_t       maxMasteringNits;     // cd/m^2 (1..65535)
	uint16_t       minMastering10k;      // 0.0001 cd/m^2 (e.g. 40 = 0.004 nit)
	uint16_t       maxCllNits;           // Maximum Content Light Level (cd/m^2)
	uint16_t       maxFallNits;          // Maximum Frame-Average Light Level (cd/m^2)
};

struct DpSdpPacket {
	uint8_t header[4];  // HB0..HB3
	uint8_t payload[30];// DB0..DB29 (DB0=ver, DB1=len, DB2..DB27=CTA-861-G 26B payload, DB28..DB29=0)
};

inline bool validChromaticity(const ChromaticityPoint &pt) {
	return pt.x <= 50000u && pt.y <= 50000u;
}

// Clamp requested HDR metadata to panel safety bounds (e.g. EDO142 508/455/0.004 nit).
inline HdrMetadata clampToPanel(const HdrMetadata &in, const PanelLuminanceBounds &bounds) {
	HdrMetadata m = in;
	if (bounds.maxPeakNits) {
		if (!m.maxMasteringNits || m.maxMasteringNits > bounds.maxPeakNits)
			m.maxMasteringNits = bounds.maxPeakNits;
		if (m.maxCllNits > bounds.maxPeakNits)
			m.maxCllNits = bounds.maxPeakNits;
	}
	if (bounds.maxFullNits) {
		if (m.maxFallNits > bounds.maxFullNits)
			m.maxFallNits = bounds.maxFullNits;
	}
	if (m.maxFallNits > m.maxCllNits && m.maxCllNits)
		m.maxFallNits = m.maxCllNits;
	if (bounds.minLuminance10k && m.minMastering10k < bounds.minLuminance10k)
		m.minMastering10k = bounds.minLuminance10k;
	return m;
}

inline void putLe16(uint8_t *dst, uint16_t v) {
	dst[0] = (uint8_t)(v & 0xFFu);
	dst[1] = (uint8_t)(v >> 8);
}

// Pack CTA-861-G DRM InfoFrame (26 bytes) + DP 1.4 SDP header (4 bytes + 2-byte CTA ver/len prefix).
// Returns false on invalid EOTF, unsupported metadataType, or out-of-range CIE coordinates.
inline bool packHdr10Sdp(const HdrMetadata &meta, DpSdpPacket &out) {
	const uint8_t eotfVal = (uint8_t)meta.eotf;
	if (eotfVal > 3u || meta.metadataType != 0u) return false;
	for (unsigned i = 0; i < 3u; ++i)
		if (!validChromaticity(meta.color.primaries[i])) return false;
	if (!validChromaticity(meta.color.whitePoint)) return false;

	for (unsigned i = 0; i < sizeof(out.payload); ++i) out.payload[i] = 0u;
	out.header[0] = kSdpHb0;
	out.header[1] = kSdpHb1Drm;
	out.header[2] = kSdpHb2Len30;
	out.header[3] = kSdpHb3Ver13;

	out.payload[0] = kCtaDrmVersion;
	out.payload[1] = kCtaDrmPayloadLen;

	uint8_t *db = &out.payload[2]; // 26-byte CTA-861-G payload (bytes 0..25)
	db[0] = eotfVal & 0x07u;
	db[1] = meta.metadataType;
	putLe16(&db[2],  meta.color.primaries[0].x);
	putLe16(&db[4],  meta.color.primaries[0].y);
	putLe16(&db[6],  meta.color.primaries[1].x);
	putLe16(&db[8],  meta.color.primaries[1].y);
	putLe16(&db[10], meta.color.primaries[2].x);
	putLe16(&db[12], meta.color.primaries[2].y);
	putLe16(&db[14], meta.color.whitePoint.x);
	putLe16(&db[16], meta.color.whitePoint.y);
	putLe16(&db[18], meta.maxMasteringNits);
	putLe16(&db[20], meta.minMastering10k);
	putLe16(&db[22], meta.maxCllNits);
	putLe16(&db[24], meta.maxFallNits);
	return true;
}

inline HdrMetadata makeEdo142Hdr10Metadata(const ColorPrimaries &primaries,
                                           uint16_t maxCllNits = kEdo142Bounds.maxPeakNits,
                                           uint16_t maxFallNits = kEdo142Bounds.maxFullNits) {
	HdrMetadata m = {
		Eotf::PqSt2084,
		0u,
		primaries,
		kEdo142Bounds.maxPeakNits,
		kEdo142Bounds.minLuminance10k,
		maxCllNits,
		maxFallNits,
	};
	return clampToPanel(m, kEdo142Bounds);
}

inline HdrMetadata makeSdrMetadata(const ColorPrimaries &primaries = kPrimariesDisplayP3,
                                   uint16_t maxNits = kEdo142Bounds.maxFullNits) {
	return {
		Eotf::SdrTraditionalGamma,
		0u,
		primaries,
		maxNits,
		kEdo142Bounds.minLuminance10k,
		maxNits,
		maxNits,
	};
}

// Display 14.00 (MTL / GLK+) Transcoder Video DIP registers (Linux intel_display_regs.h):
//   HSW_TVIDEO_DIP_CTL(trans)       = 0x60200 + trans * 0x1000
//   HSW_TVIDEO_DIP_GMP_DATA(trans,i)= 0x602E0 + trans * 0x1000 + i * 4 (9 dwords = 36 bytes = VIDEO_DIP_GMP_DATA_SIZE)
//   GLK_TVIDEO_DIP_DRM_DATA(trans,i)= 0x60440 + trans * 0x1000 + i * 4 (8 dwords = 32 bytes = VIDEO_DIP_DATA_SIZE)
//   VIDEO_DIP_ENABLE_GMP_HSW        = 1u << 4   (Display 11..14 DP/eDP SST HDR Metadata SDP slot)
//   VIDEO_DIP_ENABLE_DRM_GLK        = 1u << 28  (HDMI DRM InfoFrame DIP slot)
// Note: GLK/ICL/TGL/ADL/MTL hardware computes DIP ECC automatically when all slot dwords are written;
// Linux hsw_write_infoframe writes payload dwords first and header dword 0 LAST to trigger clock-domain crossing.
constexpr uint32_t videoDipCtlReg(int trans)                { return 0x60200u + (uint32_t)trans * 0x1000u; }
constexpr uint32_t videoDipGmpDataReg(int trans, uint32_t i){ return 0x602E0u + (uint32_t)trans * 0x1000u + i * 4u; }
constexpr uint32_t videoDipDrmDataReg(int trans, uint32_t i){ return 0x60440u + (uint32_t)trans * 0x1000u + i * 4u; }
constexpr uint32_t kVideoDipEnableGmp                       = 1u << 4;
constexpr uint32_t kVideoDipEnableDrm                       = 1u << 28;
constexpr uint32_t kVideoDipGmpDwords                       = 9u;
constexpr uint32_t kVideoDipDrmDwords                       = 8u;

struct DrmDipWords {
	uint32_t dw[kVideoDipDrmDwords];
};

inline uint32_t getLe32(const uint8_t *src) {
	return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

// Pack 4-byte SDP header (HB0..HB3) + 28-byte CTA DRM InfoFrame (DB0..DB27) into 8 little-endian MMIO dwords.
inline void packDrmDipWords(const DpSdpPacket &pkt, DrmDipWords &out) {
	out.dw[0] = getLe32(pkt.header);
	for (uint32_t i = 0; i < 7u; ++i)
		out.dw[1u + i] = getLe32(&pkt.payload[i * 4u]);
}

// Program GLK_TVIDEO_DIP_DRM_DATA (HDMI DRM InfoFrame slot) and enable VIDEO_DIP_ENABLE_DRM_GLK following
// Linux hsw_write_infoframe order:
//   1. Clear VIDEO_DIP_ENABLE_DRM_GLK in VIDEO_DIP_CTL
//   2. Write payload dwords 1..7 (full 32 bytes so HW computes ECC cleanly)
//   3. Write header dword 0 LAST (triggers transcoder clock-domain double-buffer crossing)
//   4. Set VIDEO_DIP_ENABLE_DRM_GLK + posting read
template<class Rd, class Wr>
inline bool writeDrmDip(int trans, const DrmDipWords &words, Rd rd, Wr wr) {
	if (trans < 0 || trans > 3) return false;
	const uint32_t ctlReg = videoDipCtlReg(trans);
	const uint32_t cur = rd(ctlReg);
	if (cur == 0xFFFFFFFFu) return false;
	const uint32_t disabled = cur & ~kVideoDipEnableDrm;
	wr(ctlReg, disabled);
	for (uint32_t i = 1u; i < kVideoDipDrmDwords; ++i)
		wr(videoDipDrmDataReg(trans, i), words.dw[i]);
	wr(videoDipDrmDataReg(trans, 0u), words.dw[0]);
	wr(ctlReg, disabled | kVideoDipEnableDrm);
	(void)rd(ctlReg);
	return true;
}

template<class Rd, class Wr>
inline bool disableDrmDip(int trans, Rd rd, Wr wr) {
	if (trans < 0 || trans > 3) return false;
	const uint32_t ctlReg = videoDipCtlReg(trans);
	const uint32_t cur = rd(ctlReg);
	if (cur == 0xFFFFFFFFu) return false;
	if (cur & kVideoDipEnableDrm) {
		wr(ctlReg, cur & ~kVideoDipEnableDrm);
		(void)rd(ctlReg);
	}
	return true;
}

// Program Display 11..14 DP/eDP SST HDR Metadata SDP into the GMP DIP slot
// (Linux intel_dp.c DP_SDP_GMP + Tahoe AppleIntelICLLPGraphicsFramebuffer::enableDRMDIPforDP):
//   1. Clear VIDEO_DIP_ENABLE_GMP_HSW (bit 4) in VIDEO_DIP_CTL
//   2. Write payload dwords 1..7 and trailing pad dword 8 = 0 (full 36 bytes = 9 dwords)
//   3. Write header dword 0 (HB0..HB3) LAST (triggers transcoder clock-domain crossing)
//   4. Set VIDEO_DIP_ENABLE_GMP_HSW (bit 4) + posting read
template<class Rd, class Wr>
inline bool writeDpHdrSdpDip(int trans, const DrmDipWords &words, Rd rd, Wr wr) {
	if (trans < 0 || trans > 3) return false;
	const uint32_t ctlReg = videoDipCtlReg(trans);
	const uint32_t cur = rd(ctlReg);
	if (cur == 0xFFFFFFFFu) return false;
	const uint32_t disabled = cur & ~kVideoDipEnableGmp;
	wr(ctlReg, disabled);
	for (uint32_t i = 1u; i < kVideoDipDrmDwords; ++i)
		wr(videoDipGmpDataReg(trans, i), words.dw[i]);
	for (uint32_t i = kVideoDipDrmDwords; i < kVideoDipGmpDwords; ++i)
		wr(videoDipGmpDataReg(trans, i), 0u);
	wr(videoDipGmpDataReg(trans, 0u), words.dw[0]);
	wr(ctlReg, disabled | kVideoDipEnableGmp);
	(void)rd(ctlReg);
	return true;
}

template<class Rd, class Wr>
inline bool disableDpHdrSdpDip(int trans, Rd rd, Wr wr) {
	if (trans < 0 || trans > 3) return false;
	const uint32_t ctlReg = videoDipCtlReg(trans);
	const uint32_t cur = rd(ctlReg);
	if (cur == 0xFFFFFFFFu) return false;
	if (cur & kVideoDipEnableGmp) {
		wr(ctlReg, cur & ~kVideoDipEnableGmp);
		(void)rd(ctlReg);
	}
	return true;
}

// ─── 4. Intel eDP AUX HDR Control State Machine (DPCD 0x340..0x357) ────────

constexpr uint32_t kDpcdIntelHdrCap0        = 0x340u; // 4 bytes: rev, cap1, cap2, cap3
constexpr uint32_t kDpcdIntelHdrCtrl        = 0x344u; // GETSET_CTRL_PARAMS
constexpr uint32_t kDpcdIntelBrightnessNits = 0x354u; // 4 bytes: LE16 nits + 2 zero bytes

constexpr uint8_t kIntelHdrCap1_2084Decode   = 1u << 0;
constexpr uint8_t kIntelHdrCap1_2020Gamut    = 1u << 1;
constexpr uint8_t kIntelHdrCap1_ToneMap      = 1u << 2;
constexpr uint8_t kIntelHdrCap1_NitsBright   = 1u << 4;
constexpr uint8_t kIntelHdrCap1_SdpColorim   = 1u << 6;
constexpr uint8_t kIntelHdrCap2_AuxBright    = 1u << 0;

constexpr uint8_t kIntelHdrCtrl_2084Decode   = 1u << 0;
constexpr uint8_t kIntelHdrCtrl_2020Gamut    = 1u << 1;
constexpr uint8_t kIntelHdrCtrl_NitsBright   = 1u << 4;
// DPCD 0x344 bit 6 is reserved; INTEL_EDP_HDR_TCON_SDP_OVERRIDE_AUX is bit 7 (0x80).
constexpr uint8_t kIntelHdrCtrl_SdpColorim   = 1u << 7;

enum class AuxHdrState : uint8_t {
	Unprobed = 0,
	Sdr,
	HdrActive,
	FallbackSdr,
};

struct AuxHdrController {
	AuxHdrState          state = AuxHdrState::Unprobed;
	PanelLuminanceBounds bounds = kEdo142Bounds;
	uint8_t              caps[4] = {};
	uint8_t              ctrlShadow = 0u;
	uint16_t             sdrWhiteNits = 0u;
	uint32_t             auxFailures = 0u;
	bool                 supportsPq = false;
	bool                 supportsNits = false;
	bool                 supportsSdpColorimetry = false;

	// Probe DPCD 0x340..0x343, 0x344, and 0x354..0x355.
	// aux signature: bool aux(uint32_t addr, uint8_t *buf, uint32_t len, bool write)
	template<class Aux>
	bool probe(Aux aux, PanelLuminanceBounds panelBounds = kEdo142Bounds) {
		*this = {};
		bounds = panelBounds;
		uint8_t c[4] = {}, ctrl = 0u, nits[2] = {};
		if (!aux(kDpcdIntelHdrCap0, c, 4u, false) || c[0] == 0u || c[0] == 0xFFu) {
			++auxFailures;
			return false;
		}
		if (!aux(kDpcdIntelHdrCtrl, &ctrl, 1u, false) ||
		    !aux(kDpcdIntelBrightnessNits, nits, 2u, false)) {
			++auxFailures;
			return false;
		}
		for (unsigned i = 0; i < 4u; ++i) caps[i] = c[i];
		ctrlShadow = ctrl;
		sdrWhiteNits = (uint16_t)(nits[0] | ((uint16_t)nits[1] << 8));
		supportsPq = (c[1] & kIntelHdrCap1_2084Decode) != 0u;
		supportsNits = ((c[1] & kIntelHdrCap1_NitsBright) != 0u) && ((c[2] & kIntelHdrCap2_AuxBright) != 0u);
		supportsSdpColorimetry = (c[1] & kIntelHdrCap1_SdpColorim) != 0u;
		state = (ctrl & kIntelHdrCtrl_2084Decode) ? AuxHdrState::HdrActive : AuxHdrState::Sdr;
		return true;
	}

	uint16_t clampSdrWhiteNits(uint16_t requestedNits) const {
		const uint16_t hardCap = bounds.maxFullNits ? bounds.maxFullNits : kEdo142Bounds.maxFullNits;
		const uint16_t peakCap = bounds.maxPeakNits ? bounds.maxPeakNits : kEdo142Bounds.maxPeakNits;
		const uint16_t ceiling = hardCap < peakCap ? hardCap : peakCap;
		if (requestedNits == 0u) return 1u;
		return requestedNits > ceiling ? ceiling : requestedNits;
	}

	// Enable PQ HDR mode over Intel eDP AUX with luminance clamping and readback verification.
	// Any AUX write or readback failure rolls back DPCD 0x344 to SDR and transitions to FallbackSdr.
	template<class Aux>
	bool enableHdr(Aux aux, uint16_t sdrWhiteTargetNits, bool useSdpColorimetry = false) {
		if (state == AuxHdrState::Unprobed || !supportsPq || !supportsNits) return false;
		uint8_t curCtrl = 0u;
		if (!aux(kDpcdIntelHdrCtrl, &curCtrl, 1u, false)) {
			++auxFailures;
			state = AuxHdrState::FallbackSdr;
			return false;
		}
		const uint16_t clampedNits = clampSdrWhiteNits(sdrWhiteTargetNits);
		uint8_t nitsBuf[4] = {(uint8_t)(clampedNits & 0xFFu), (uint8_t)(clampedNits >> 8), 0u, 0u};
		if (!aux(kDpcdIntelBrightnessNits, nitsBuf, 4u, true)) {
			++auxFailures;
			rollbackToSdr(aux, curCtrl);
			return false;
		}
		uint8_t nextCtrl = (uint8_t)(curCtrl | kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_NitsBright);
		if (useSdpColorimetry && supportsSdpColorimetry)
			nextCtrl |= kIntelHdrCtrl_SdpColorim;
		if (!aux(kDpcdIntelHdrCtrl, &nextCtrl, 1u, true)) {
			++auxFailures;
			rollbackToSdr(aux, curCtrl);
			return false;
		}
		uint8_t verifyCtrl = 0u;
		if (!aux(kDpcdIntelHdrCtrl, &verifyCtrl, 1u, false) ||
		    (verifyCtrl & (kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_NitsBright)) !=
		    (kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_NitsBright)) {
			++auxFailures;
			rollbackToSdr(aux, curCtrl);
			return false;
		}
		ctrlShadow = verifyCtrl;
		sdrWhiteNits = clampedNits;
		state = AuxHdrState::HdrActive;
		return true;
	}

	// Update SDR white level in nits while keeping panel hard luminance cap (<= 455 nit full-screen).
	template<class Aux>
	bool setLuminanceNits(Aux aux, uint16_t requestedNits) {
		if (state == AuxHdrState::Unprobed || !supportsNits) return false;
		const uint16_t clamped = clampSdrWhiteNits(requestedNits);
		uint8_t nitsBuf[4] = {(uint8_t)(clamped & 0xFFu), (uint8_t)(clamped >> 8), 0u, 0u};
		if (!aux(kDpcdIntelBrightnessNits, nitsBuf, 4u, true)) {
			++auxFailures;
			if (state == AuxHdrState::HdrActive) rollbackToSdr(aux, ctrlShadow);
			return false;
		}
		sdrWhiteNits = clamped;
		return true;
	}

	// Cleanly exit HDR mode back to SDR (clearing 2084 decode + SDP colorimetry, preserving nits backlight bit).
	template<class Aux>
	bool disableHdr(Aux aux) {
		if (state == AuxHdrState::Unprobed) return false;
		uint8_t curCtrl = ctrlShadow;
		(void)aux(kDpcdIntelHdrCtrl, &curCtrl, 1u, false);
		uint8_t sdrCtrl = (uint8_t)(curCtrl & ~(kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_SdpColorim));
		if (!aux(kDpcdIntelHdrCtrl, &sdrCtrl, 1u, true)) {
			++auxFailures;
			state = AuxHdrState::FallbackSdr;
			return false;
		}
		ctrlShadow = sdrCtrl;
		state = AuxHdrState::Sdr;
		return true;
	}

	// Emergency / sleep / fault rollback: unconditionally clear 2084 decode + SDP colorimetry on DPCD 0x344.
	template<class Aux>
	void rollbackToSdr(Aux aux) {
		if (state == AuxHdrState::Unprobed) return;
		uint8_t curCtrl = ctrlShadow;
		(void)aux(kDpcdIntelHdrCtrl, &curCtrl, 1u, false);
		rollbackToSdr(aux, curCtrl);
	}

private:
	template<class Aux>
	void rollbackToSdr(Aux aux, uint8_t priorCtrl) {
		uint8_t safeCtrl = (uint8_t)(priorCtrl & ~(kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_SdpColorim));
		(void)aux(kDpcdIntelHdrCtrl, &safeCtrl, 1u, true);
		ctrlShadow = safeCtrl;
		state = AuxHdrState::FallbackSdr;
	}
};

} // namespace xehdr
