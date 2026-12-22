// SPDX-License-Identifier: MIT
#pragma once
#include "guc_abi.h"
#include "uapi/xe_drm.h"
#ifndef KERNEL
#include <string.h>
#endif

// Wa_22016122933 applies only to shared buffers on the MTL media GT.
static inline bool xeMediaUc(uint32_t gt, uint32_t media) { return gt != 0 && media == 1300; }

static inline bool xeGucMmioSuccess(uint32_t h) { return h != ~0u && ((h >> 28) & 7) == 7; }

static inline bool xeHucLoadSuccess(uint32_t v) { return v != ~0u && (v & 1u); }

static inline bool xeQueueMediaClass(uint16_t cls) {
	return cls == DRM_XE_ENGINE_CLASS_VIDEO_DECODE || cls == DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE;
}

static inline bool xeQueueGtValid(uint16_t cls, uint16_t gtId, uint8_t maxGtPerTile) {
	return gtId < maxGtPerTile && gtId == (xeQueueMediaClass(cls) ? 1u : 0u);
}

// GSC CPD entries describe the CSS header and ucode. The RSA follows them.
static inline bool hucLayout(const uint8_t *d, uint32_t sz, uint32_t *css, uint32_t *ucode,
                             uint32_t *rsa, uint32_t *ver) {
	if (!d || sz < 16 || memcmp(d, "$CPD", 4)) return false;
	uint32_t n, hl = d[10];
	memcpy(&n, d + 4, 4);
	if (hl < 16 || hl > sz || n > (sz - hl) / 24) return false;
	for (uint32_t i = 0; i < n; i++) {
		const uint8_t *e = d + hl + i * 24;
		if (strncmp(reinterpret_cast<const char *>(e), "huc_fw", 12)) continue;
		uint32_t off, len;
		memcpy(&off, e + 12, 4);
		memcpy(&len, e + 16, 4);
		off &= 0x1ffffff;
		uc_css_header h;
		if (off < hl + n * 24 || off > sz || len > sz - off || len < sizeof(h)) return false;
		memcpy(&h, d + off, sizeof(h));
		if (h.header_size_dw != sizeof(h) / 4 + h.key_size_dw + h.modulus_size_dw + h.exponent_size_dw ||
			h.size_dw < h.header_size_dw || h.key_size_dw != 96) return false;
		const uint64_t bytes = 4ull * (h.size_dw - h.header_size_dw);
		if (sizeof(h) + bytes > len || sizeof(h) + bytes + h.key_size_dw * 4 > sz - off) return false;
		*css = off;
		*ucode = (uint32_t)bytes;
		*rsa = h.key_size_dw * 4;
		*ver = h.sw_version;
		return true;
	}
	return false;
}

static inline uint32_t xeGucBase(uint32_t hucSize) {
	return (hucSize + (16u << 10) + 0x3fff) & ~0x3fffu;
}

static inline bool xeHucFits(uint32_t offsetReg, uint32_t ucode) {
	return sizeof(uc_css_header) + ucode + (16u << 10) <= (offsetReg & 0xffffc000);
}

struct XeGucWa {
	uint32_t flags, bytes;
	uint32_t klvs[4];
};

static inline XeGucWa xeGucWa(uint32_t gfx, uint32_t media, bool gt1) {
	const uint32_t dualQueue = gt1 ? 0 : 1u << 11;
	if (gt1 ? media == 1300 : gfx < 2000) {
		// Wa_14018913170 TSC check on RC6, Wa_16021333562 and Wa_16026508708
		return {dualQueue | 1u << 22, 8, {0x90020000, 0x900b0000}};
	}
	if (gt1) return {0, 8, {0x900b0000, 0x900e0000}};
	return {dualQueue, 16, {0x90050000, 0x90070000, 0x90090000, 0x900b0000}};
}

static inline uint32_t xeMediaCctl(uint32_t uc) {
	return 0x3f7eu << 16 | uc << 8 | uc << 1;
}
