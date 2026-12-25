// SPDX-License-Identifier: MIT
// Include after the framebuffer declaration. The host fixture supplies the same
// timing fields and SDK types without constructing a live IOFramebuffer.
#pragma once

namespace xetiming {

// Allowed HDR/EDR dynamic ranges when fHdrAllowed is explicitly enabled:
// SDR (0x01), HDR10 / PQ (0x02), TraditionalGammaHDR (0x10), TraditionalGammaSDR (0x20, IOGRAPHICSTYPES_REV 72).
// Numeric masks match IOGraphicsTypes.h and stay compatible with older MacKernelSDK headers.
// Dolby Vision normal/tunnel modes (0x04/0x08) remain rejected.
constexpr uint32_t kAllowedHdrDynamicRange =
	(uint32_t)kIORangeDynamicRangeSDR | 0x0002u | 0x0010u | 0x0020u;

// RGB 4:4:4 pixel encoding (0 = unspecified, 0x0001 = RGB444).
constexpr uint32_t kAllowedHdrPixelEncoding = 0x0001u;
// 8-bpc (0x0002) and 10-bpc (0x0004) RGB link depths.
constexpr uint32_t kAllowedHdrBpcMask = 0x0002u | 0x0004u;
// NativeRGB (0x01) | sRGB (0x02) | DCIP3 (0x04) | WGRGB (0x20) | BT709 (0x80) | BT2020 (0x100) | BT2100 (0x200).
constexpr uint32_t kAllowedHdrColorimetryMask = 0x03A7u;

struct Config {
	bool fUma = false, fScalerPublished = false, fVrrAllowed = false, fVrrCapable = false;
	xepanel::Timing fNativeRange = {};
	int fHomeOwned = -1;
	uint32_t fWidth = 0, fHeight = 0, fHT = 0, fVT = 0, fVrrMinHz = 0, fVrrMaxHz = 0;
	uint64_t fPclk = 0, fPclkMax = 0;
	uint32_t fLinkRateKhz = 0, fLinkLanes = 0; // Optional DP link cap (0 = skip extra 8b/10b check)
};

// Validate dynamicRange plus HDR/EDR pixel encoding, bit-depth, colorimetry, and DP 8b/10b link bandwidth.
inline const char *checkDynamicRange(const IODetailedTimingInformationV2 &t, bool fHdrAllowed = false,
                                     uint32_t linkRateKhz = 0, uint32_t linkLanes = 0)
{
	const uint32_t dr = t.dynamicRange;
	if (!fHdrAllowed) {
		if (dr & ~(uint32_t)kIORangeDynamicRangeSDR) return "HDR";
		return nullptr;
	}
	if (dr & ~kAllowedHdrDynamicRange) return "HDR";
	const bool isHdr = (dr & ~(uint32_t)kIORangeDynamicRangeSDR) != 0u;
	if (!isHdr) return nullptr;
	if (t.pixelEncoding && (t.pixelEncoding & ~kAllowedHdrPixelEncoding)) return "HDR pixel encoding";
	if (t.bitsPerColorComponent && (t.bitsPerColorComponent & ~kAllowedHdrBpcMask)) return "HDR bpc";
	if (t.colorimetry && (t.colorimetry & ~kAllowedHdrColorimetryMask)) return "HDR colorimetry";
	if (linkRateKhz && linkLanes) {
		// DP 8b/10b payload bandwidth: linkRateKhz * 1000 * lanes * 8 bits/s.
		const uint32_t bpc = (t.bitsPerColorComponent & 0x0004u) || !t.bitsPerColorComponent ? 10u : 8u;
		const uint64_t maxBitsPerSec = (uint64_t)linkRateKhz * 1000ull * (uint64_t)linkLanes * 8ull;
		if (t.pixelClock > maxBitsPerSec / (3ull * bpc)) return "HDR link bandwidth";
	}
	return nullptr;
}

inline const char *progCheck(const Config &c, const IODetailedTimingInformationV2 &t, bool fHdrAllowed = false)
{
	if (c.fUma && (t.verticalActive + t.verticalBlanking != c.fVT || t.pixelClock != c.fPclk)) return "fixed eDP timing";
	if (t.horizontalActive != c.fWidth || t.verticalActive != c.fHeight) return "active size";
	if (t.horizontalActive + t.horizontalBlanking != c.fHT) return "horizontal total";
	// syncs: the firmware's stay on the pipe (nothing reprograms them); a timing that names others (DisplayID's
	// minus-one fields, polarity bits) still runs the same raster, so they are not a reason to refuse it
	const uint32_t vt = t.verticalActive + t.verticalBlanking;
	if (vt < c.fVT || vt > 8192) return "vertical total";
	if (t.horizontalBorderLeft || t.horizontalBorderRight || t.verticalBorderTop || t.verticalBorderBottom) return "borders";
	// HiDPI: a scaled timing (horizontalScaled above the active width) is reported accelerator backed
	// (validateDetailedTiming): WindowServer renders the larger image and scales it to the panel on the GPU, and the pipe
	// runs the panel's size at this timing (setDisplayMode). The display engine's scaler is not used, so its display
	// clock limit (icl_plane_min_cdclk) does not apply; the sizes stay within what was tested: at most 4096x2304, the
	// plane scaler's source limit on display 14 (skl_scaler.c), and a factor below 3. WAS (first 0.1.3 builds): the plane
	// scaler downscaled them, which the display clock held to about 100 Hz.
	if (t.horizontalScaled || t.verticalScaled) {
		const uint32_t sw = t.horizontalScaled, sh = t.verticalScaled;
		if (sw != t.horizontalActive || sh != t.verticalActive) {
			if (!c.fScalerPublished || c.fHomeOwned < 0) return "no HiDPI home surface";
			if (!sw || !sh) return "upscaled timing";
			const bool smaller = sw < t.horizontalActive || sh < t.verticalActive;
			const bool larger = sw > t.horizontalActive || sh > t.verticalActive;
			if (smaller) {
				// BMG keeps downscale-only programmable timings (smaller modes are EDID driver modes).
				// MTL UMA admits GPU-upscaled programmable HiDPI canvases (e.g. 2560x1706 on 2880x1920)
				// within sane bounds (<3x upscale, no mixed-axis scaling); the plane stays native.
				if (!c.fUma || larger || sw < 640 || sh < 480 ||
				    (uint64_t)sw * 3 <= t.horizontalActive || (uint64_t)sh * 3 <= t.verticalActive)
					return "upscaled timing";
			}
			if (t.horizontalScaledInset || t.verticalScaledInset || t.scalerFlags) return "scaler inset or flags";
			if (sw > kScalerMaxW || (c.fUma && sh > kScalerMaxH) || (uint64_t)((sw * 4 + 63) & ~63u) * sh > kHomeMax) return "scaled size above the scaler's";
			const uint32_t hs = (uint32_t)(((uint64_t)sw << 16) / t.horizontalActive), vs = (uint32_t)(((uint64_t)sh << 16) / t.verticalActive);
			if (hs >= 0x30000 || vs >= 0x30000) return "downscale of 3 or more";
			const uint64_t hsc = (hs & ~0xFFFFu) + 2ull * (hs & 0xFFFFu);
			const uint64_t rateK = ((t.pixelClock / 1000) * hsc * vs + (1ull << 32) - 1) >> 32;
			(void)rateK;   // not the display engine's scaling (see above): its clock limit does not apply
		}
	}
	if (t.signalConfig & kIOInterlacedCEATiming) return "interlaced";
	if (const char *hdrWhy = checkDynamicRange(t, fHdrAllowed, c.fLinkRateKhz, c.fLinkLanes)) return hdrWhy;
	// the link was trained for the firmware's pixel clock: anything up to it is an M/N change on the same link
	if (!c.fPclk || t.pixelClock > c.fPclkMax + c.fPclkMax / 200 || t.pixelClock < c.fPclk / 8) return "pixel clock";
	const uint64_t hz = t.pixelClock / ((uint64_t)c.fHT * vt);
	if (c.fVrrMaxHz && hz > c.fVrrMaxHz + 1) return "refresh above the panel's";
	if (t.verticalBlankingExtension) {
		if (!c.fVrrCapable || !c.fVrrAllowed) return "variable refresh not available";
		if (c.fUma && !c.fNativeRange.accepts(t.verticalBlankingExtension)) return "blanking extension";
		const uint64_t longest = t.pixelClock / ((uint64_t)c.fHT * (c.fVrrMinHz ? c.fVrrMinHz : 1));
		if (vt + t.verticalBlankingExtension > longest + 2 || vt + t.verticalBlankingExtension > 0xFFFFF) return "blanking extension";
	}
	return nullptr;
}

} // namespace xetiming

const char *IntelXeFramebuffer::progCheck(const IODetailedTimingInformationV2 &t) const
{
	const xetiming::Config cfg = {
		fUma, fScalerPublished, fVrrAllowed, fVrrCapable,
		fNativeRange, fHomeOwned,
		fWidth, fHeight, fHT, fVT, fVrrMinHz, fVrrMaxHz,
		fPclk, fPclkMax, 0u, 0u
	};
	return xetiming::progCheck(cfg, t, false);
}
