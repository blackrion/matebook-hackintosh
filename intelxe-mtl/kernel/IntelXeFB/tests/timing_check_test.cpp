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
	t.verticalBlankingExtension = 1800; expect(nullptr);
	t.verticalBlankingExtension = 1801; expect("blanking extension");
	t.verticalBlankingExtension = ~0u; expect("blanking extension");
	fb.fUma = false;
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
}
