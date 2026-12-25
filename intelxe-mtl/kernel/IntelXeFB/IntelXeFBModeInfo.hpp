// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/graphics/IOGraphicsTypes.h>
#include "IntelXePanel.hpp"

namespace xefbmode {
constexpr uint32_t cursorDim = 256;
constexpr uint32_t cursorBytes = cursorDim * cursorDim * sizeof(uint32_t);

// convertCursorImage can pad to the full descriptor before returning dimensions.
inline uint32_t cursorLimit(uint32_t canvas, uint32_t panel) {
	if (!panel) return 0;
	return canvas >= panel ? cursorDim : uint32_t(uint64_t(cursorDim) * canvas / panel);
}
inline bool cursor(IOHardwareCursorDescriptor &d, IOHardwareCursorInfo &ci, uint32_t *pixels,
                   uint32_t bytes, uint32_t w, uint32_t h, uint32_t panelW, uint32_t panelH) {
	d = {}; ci = {};
	d.majorVersion = kHardwareCursorDescriptorMajorVersion; d.minorVersion = kHardwareCursorDescriptorMinorVersion;
	d.width = cursorLimit(w, panelW); d.height = cursorLimit(h, panelH);
	d.bitDepth = 32; // direct ARGB, including on a packed 10-bit primary
	d.supportedSpecialEncodings = kTransparentEncodedPixel;
	ci.majorVersion = kHardwareCursorInfoMajorVersion; ci.minorVersion = kHardwareCursorInfoMinorVersion;
	if (!pixels || !d.width || !d.height || d.width * d.height > bytes / sizeof(*pixels)) return false;
	ci.hardwareCursorData = reinterpret_cast<UInt8 *>(pixels);
	return true;
}
inline uint32_t depths(bool ten) {
	return kIODisplayRGBColorComponentBits8 | (ten ? kIODisplayRGBColorComponentBits10 : 0);
}
inline uint32_t preferredDepth(bool ten) { return ten ? 1 : 0; }

inline const char *packedBlock(bool panel, bool native, bool slots, bool tile, bool dpt) {
	if (!panel) return "panel";
	if (!native) return "native-scanout";
	if (!slots) return "slots";
	if (!tile) return "tile4";
	return dpt ? nullptr : "dpt";
}

// Keep the old selection only if its timing is live again. Resume already tried it.
template<class Id, class Enable>
inline void recoverVariable(Id &mode, bool &wants, uint32_t &ext, Id fixed, uint32_t oldExt, Enable enable) {
	ext = oldExt;
	if (wants && oldExt && enable()) return;
	mode = fixed; wants = false; ext = 0;
}

// Only take over the native panel's known flip-line configuration. Values are raw (N-1).
inline bool inheritedRange(const xepanel::Timing &range, uint32_t minReg, uint32_t maxReg, uint32_t flipReg) {
	return range.accepts(1) && minReg == range.min - 1 && maxReg >= minReg && maxReg < range.max &&
	       flipReg >= minReg && flipReg <= maxReg;
}

// Append after all fixed ids so saved HiDPI selections remain stable.
template<class Mode, unsigned N>
inline int appendVariable(Mode (&modes)[N], int &count, bool allowed, const xepanel::Timing &range) {
	if (!allowed || !range.accepts(1) || count <= 0 || unsigned(count) > N / 2) return 0;
	const int fixed = count;
	for (int i = 0; i < fixed; ++i) modes[count++] = modes[i];
	return fixed + 1;
}

// Unified IODisplayModeInformation::flags and connectFlags() computation.
inline IOOptionBits displayModeFlags(bool valid, bool isDefault, bool stretched, bool accelBacked) {
	if (!valid) return 0;
	IOOptionBits flags = kDisplayModeValidFlag | kDisplayModeSafeFlag;
	if (isDefault) flags |= kDisplayModeDefaultFlag;
	if (stretched) flags |= kDisplayModeStretchedFlag;
	if (accelBacked) flags |= kDisplayModeAcceleratorBackedFlag;
	return flags;
}

// On MTL UMA internal eDP, every mode (including 1:1 native 2880x1920 -> 1440x960 @2x)
// scans out through the GPU accelerator onto the native panel plane, keeping all HiDPI
// modes uniform with scaled presets for CoreDisplay 30-bit (ARGB2101010 / l10r) selection.
// BMG stays unchanged (only scaled programmable / GPU-scaled driver modes set the flag).
inline bool modeAccelBacked(bool umaInternal, bool progScaled, bool gpuScaled) {
	return umaInternal || progScaled || gpuScaled;
}

// kConnectionControllerDitherControl reporting for MTL UMA internal eDP.
inline uintptr_t ditherControl(bool native10Bpc, bool ditherOn) {
	if (native10Bpc || !ditherOn) return kIODisplayDitherDisable;
	return kIODisplayDitherSpatial;
}

// IOFBScalerInfo::scalerFeatures: BMG stays downscale-only (smaller modes come from EDID driver modes);
// MTL UMA also advertises upsampling so CoreDisplay installs smaller-than-panel HiDPI presets
// (e.g. 2560x1706 -> 1280x853 @2x "Larger Text") scaled by WindowServer onto the native panel plane.
inline uint32_t scalerFeatures(bool uma) {
	return kIOScaleCanDownSamplePixels | (uma ? kIOScaleCanUpSamplePixels : 0u);
}

// Boot/shutdown diagnostic NVRAM writes are off by default to avoid SPI flash wear on every boot/shutdown;
// opt in explicitly with -intelxefb_nvram_diag or intelxefb_nvram_diag=1.
inline bool nvramDiagEnabled(bool flagArg, bool valuePresent, int valueArg) {
	return flagArg || (valuePresent && valueArg == 1);
}
} // namespace xefbmode
