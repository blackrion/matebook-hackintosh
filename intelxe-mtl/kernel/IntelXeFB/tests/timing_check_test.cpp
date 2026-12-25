// SPDX-License-Identifier: MIT
#include <IOKit/graphics/IOGraphicsTypes.h>
#include "IntelXePanel.hpp"
#include <cassert>
#include <cstring>

constexpr uint32_t kScalerMaxW = 4096, kScalerMaxH = 2304, kHomeMax = kScalerMaxW * kScalerMaxH * 4;
struct IntelXeFramebuffer {
	bool fUma = true, fScalerPublished = true, fVrrAllowed = true, fVrrCapable = true;
	xepanel::Timing fNativeRange = {1200, 3000, 119};
	int fHomeOwned = 0;
	uint32_t fWidth = 1920, fHeight = 1080, fHT = 2000, fVT = 1200, fVrrMinHz = 48, fVrrMaxHz = 120;
	uint64_t fPclk = 288000000, fPclkMax = 288000000;
	const char *progCheck(const IODetailedTimingInformationV2 &t) const;
};
#include "IntelXeTimingCheck.h"

int main() {
	IntelXeFramebuffer fb;
	IODetailedTimingInformationV2 base = {};
	base.horizontalActive = 1920; base.horizontalBlanking = 80;
	base.verticalActive = 1080; base.verticalBlanking = 120;
	base.pixelClock = 288000000;
	auto t = base;
	auto expect = [&](const char *why) {
		const char *got = fb.progCheck(t);
		assert(why ? got && !strcmp(why, got) : !got);
		t = base;
	};
	expect(nullptr);
	t.horizontalActive--; t.verticalBlanking++; expect("fixed eDP timing");
	t.pixelClock--; expect("fixed eDP timing");
	t.horizontalScaled = 2000; t.verticalScaled = 2305; expect("scaled size above the scaler's");
	// MTL UMA allows GPU-upscaled programmable HiDPI canvases (e.g. 2560x1706 on 2880x1920)
	t.horizontalScaled = 1600; t.verticalScaled = 900; expect(nullptr);
	t.horizontalScaled = 639; t.verticalScaled = 480; expect("upscaled timing");
	t.horizontalScaled = 640; t.verticalScaled = 360; expect("upscaled timing"); // >=3x upscale
	t.horizontalScaled = 1600; t.verticalScaled = 1200; expect("upscaled timing"); // mixed-axis
	t.horizontalScaled = 1600; t.verticalScaled = 0; expect("upscaled timing");
	t.verticalBlankingExtension = 1800; expect(nullptr);
	t.verticalBlankingExtension = 1801; expect("blanking extension");
	t.verticalBlankingExtension = ~0u; expect("blanking extension");
	fb.fUma = false;
	t.horizontalScaled = 1600; t.verticalScaled = 900; expect("upscaled timing"); // BMG stays downscale-only
	t.horizontalScaled = 2000; t.verticalScaled = 2305; expect(nullptr);
	t.horizontalActive--; expect("active size");
	t.horizontalBlanking++; expect("horizontal total");
	t.verticalBlanking--; expect("vertical total");
	t.verticalBlanking = 8192 - 1080; expect(nullptr);
	t.verticalBlanking = 8193 - 1080; expect("vertical total");
	t.verticalBorderTop = 1; expect("borders");
	fb.fHomeOwned = -1;
	t.horizontalScaled = 3840; expect("no HiDPI home surface");
	fb.fHomeOwned = 0;
	t.horizontalScaled = 3840; expect("upscaled timing");
	t.horizontalScaled = 3840; t.verticalScaled = 2160; t.scalerFlags = 1; expect("scaler inset or flags");
	t.horizontalScaled = 4096; t.verticalScaled = 2304; expect(nullptr);
	t.horizontalScaled = 4097; t.verticalScaled = 2304; expect("scaled size above the scaler's");
	t.horizontalScaled = 1920; t.verticalScaled = 3240; expect("downscale of 3 or more");
	t.signalConfig = kIOInterlacedCEATiming; expect("interlaced");
	t.dynamicRange = ~kIORangeDynamicRangeSDR; expect("HDR");
	t.pixelClock = 36000000; expect(nullptr);
	t.pixelClock = 35999999; expect("pixel clock");
	t.pixelClock = 289440000; expect(nullptr);
	t.pixelClock = 289440001; expect("pixel clock");
	fb.fVrrMaxHz = 118; expect("refresh above the panel's");
	fb.fVrrMaxHz = 119;
	t.verticalBlankingExtension = 1802; expect(nullptr);
	t.verticalBlankingExtension = 1803; expect("blanking extension");
	fb.fVrrAllowed = false;
	t.verticalBlankingExtension = 1803; expect("variable refresh not available");

	// Opt-in HDR / EDR timing check (default fHdrAllowed=false stays 100% SDR-only)
	xetiming::Config hdrCfg = {};
	hdrCfg.fUma = true;
	hdrCfg.fScalerPublished = true;
	hdrCfg.fVrrAllowed = true;
	hdrCfg.fVrrCapable = true;
	hdrCfg.fHomeOwned = 0;
	hdrCfg.fWidth = 2880; hdrCfg.fHeight = 1920;
	hdrCfg.fHT = 3250; hdrCfg.fVT = 2048;
	hdrCfg.fVrrMinHz = 48; hdrCfg.fVrrMaxHz = 120;
	hdrCfg.fPclk = 798720000ull; hdrCfg.fPclkMax = 798720000ull;
	hdrCfg.fLinkRateKhz = 810000u; // HBR3 4-lane = 25.92 Gbps payload
	hdrCfg.fLinkLanes = 4u;

	IODetailedTimingInformationV2 edo = {};
	edo.horizontalActive = 2880; edo.horizontalBlanking = 370;
	edo.verticalActive = 1920; edo.verticalBlanking = 128;
	edo.pixelClock = 798720000ull;
	edo.pixelEncoding = 0x0001; // RGB444
	edo.bitsPerColorComponent = 0x0004; // 10-bpc
	edo.colorimetry = 0x0105; // Native | DCIP3 | BT2020
	edo.dynamicRange = kIORangeDynamicRangeHDR10;

	// Default fHdrAllowed=false refuses HDR10
	assert(xetiming::progCheck(hdrCfg, edo) && !strcmp(xetiming::progCheck(hdrCfg, edo), "HDR"));
	// Opt-in fHdrAllowed=true admits valid HDR10 + TraditionalGammaHDR
	assert(!xetiming::progCheck(hdrCfg, edo, true));
	edo.dynamicRange = kIORangeDynamicRangeSDR | kIORangeDynamicRangeHDR10;
	assert(!xetiming::progCheck(hdrCfg, edo, true));
	edo.dynamicRange = kIORangeDynamicRangeTraditionalGammaHDR;
	assert(!xetiming::progCheck(hdrCfg, edo, true));
	// Dolby Vision remains rejected even with fHdrAllowed=true
	edo.dynamicRange = kIORangeDynamicRangeDolbyNormalMode;
	assert(xetiming::progCheck(hdrCfg, edo, true) && !strcmp(xetiming::progCheck(hdrCfg, edo, true), "HDR"));
	edo.dynamicRange = kIORangeDynamicRangeDolbyTunnelMode;
	assert(xetiming::progCheck(hdrCfg, edo, true) && !strcmp(xetiming::progCheck(hdrCfg, edo, true), "HDR"));
	// Pixel format / bpc / colorimetry / DP link bandwidth boundaries
	edo.dynamicRange = kIORangeDynamicRangeHDR10;
	edo.pixelEncoding = 0x0002; // non-RGB
	assert(!strcmp(xetiming::progCheck(hdrCfg, edo, true), "HDR pixel encoding"));
	edo.pixelEncoding = 0x0001;
	edo.bitsPerColorComponent = 0x0008; // 12-bpc unsupported
	assert(!strcmp(xetiming::progCheck(hdrCfg, edo, true), "HDR bpc"));
	edo.bitsPerColorComponent = 0x0004;
	edo.colorimetry = 0x0010; // xvYCC unsupported
	assert(!strcmp(xetiming::progCheck(hdrCfg, edo, true), "HDR colorimetry"));
	edo.colorimetry = 0x0105;
	// HBR2 4-lane (17.28 Gbps) cannot carry 798.72 MHz * 30 bpp (23.96 Gbps)
	hdrCfg.fLinkRateKhz = 540000u;
	assert(!strcmp(xetiming::progCheck(hdrCfg, edo, true), "HDR link bandwidth"));

	// MateBook 14 2024 EDO142 (2880x1920): DisplayProductID-142 "Larger Text" 2560x1706 (1280x853 @2x)
	IODetailedTimingInformationV2 largerText = {};
	largerText.horizontalActive = 2880; largerText.horizontalBlanking = 370;
	largerText.verticalActive = 1920; largerText.verticalBlanking = 128;
	largerText.pixelClock = 798720000ull;
	largerText.horizontalScaled = 2560; largerText.verticalScaled = 1706;
	assert(!xetiming::progCheck(hdrCfg, largerText, false));
	// BMG (fUma=false) continues rejecting upscaled programmable timing
	xetiming::Config bmgCfg = hdrCfg; bmgCfg.fUma = false;
	assert(!strcmp(xetiming::progCheck(bmgCfg, largerText, false), "upscaled timing"));
	// 3x upscale boundary (960x640 -> 2880x1920) is rejected on UMA
	largerText.horizontalScaled = 960; largerText.verticalScaled = 640;
	assert(!strcmp(xetiming::progCheck(hdrCfg, largerText, false), "upscaled timing"));
}
