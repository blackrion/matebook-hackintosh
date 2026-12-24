// SPDX-License-Identifier: MIT
// Include after the framebuffer declaration. The host fixture supplies the same
// timing fields and SDK types without constructing a live IOFramebuffer.
#pragma once

const char *IntelXeFramebuffer::progCheck(const IODetailedTimingInformationV2 &t) const
{
	if (fUma && (t.verticalActive + t.verticalBlanking != fVT || t.pixelClock != fPclk)) return "fixed eDP timing";
	if (t.horizontalActive != fWidth || t.verticalActive != fHeight) return "active size";
	if (t.horizontalActive + t.horizontalBlanking != fHT) return "horizontal total";
	// syncs: the firmware's stay on the pipe (nothing reprograms them); a timing that names others (DisplayID's
	// minus-one fields, polarity bits) still runs the same raster, so they are not a reason to refuse it
	const uint32_t vt = t.verticalActive + t.verticalBlanking;
	if (vt < fVT || vt > 8192) return "vertical total";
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
			if (!fScalerPublished || fHomeOwned < 0) return "no HiDPI home surface";
			if (!sw || !sh || sw < t.horizontalActive || sh < t.verticalActive) return "upscaled timing";
			if (t.horizontalScaledInset || t.verticalScaledInset || t.scalerFlags) return "scaler inset or flags";
			if (sw > kScalerMaxW || (fUma && sh > kScalerMaxH) || (uint64_t)((sw * 4 + 63) & ~63u) * sh > kHomeMax) return "scaled size above the scaler's";
			const uint32_t hs = (uint32_t)(((uint64_t)sw << 16) / t.horizontalActive), vs = (uint32_t)(((uint64_t)sh << 16) / t.verticalActive);
			if (hs >= 0x30000 || vs >= 0x30000) return "downscale of 3 or more";
			const uint64_t hsc = (hs & ~0xFFFFu) + 2ull * (hs & 0xFFFFu);
			const uint64_t rateK = ((t.pixelClock / 1000) * hsc * vs + (1ull << 32) - 1) >> 32;
			(void)rateK;   // not the display engine's scaling (see above): its clock limit does not apply
		}
	}
	if (t.signalConfig & kIOInterlacedCEATiming) return "interlaced";
	if (t.dynamicRange & ~(uint32_t)kIORangeDynamicRangeSDR) return "HDR";
	// the link was trained for the firmware's pixel clock: anything up to it is an M/N change on the same link
	if (!fPclk || t.pixelClock > fPclkMax + fPclkMax / 200 || t.pixelClock < fPclk / 8) return "pixel clock";
	const uint64_t hz = t.pixelClock / ((uint64_t)fHT * vt);
	if (fVrrMaxHz && hz > fVrrMaxHz + 1) return "refresh above the panel's";
	if (t.verticalBlankingExtension) {
		if (!fVrrCapable || !fVrrAllowed) return "variable refresh not available";
		if (fUma && !fNativeRange.accepts(t.verticalBlankingExtension)) return "blanking extension";
		const uint64_t longest = t.pixelClock / ((uint64_t)fHT * (fVrrMinHz ? fVrrMinHz : 1));
		if (vt + t.verticalBlankingExtension > longest + 2 || vt + t.verticalBlankingExtension > 0xFFFFF) return "blanking extension";
	}
	return nullptr;
}
