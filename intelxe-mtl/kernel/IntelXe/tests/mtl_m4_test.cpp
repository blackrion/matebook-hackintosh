// SPDX-License-Identifier: MIT
// From repo root: c++ -std=c++17 -Ikernel/IntelXe kernel/IntelXe/{tests/mtl_m4_test,xe_platform}.cpp
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include "xe_m1a.h"
#include "xe_m1b.h"
#include "xe_m4.h"

static void firmware(const char *path, uint32_t version, uint32_t code) {
	FILE *file = fopen(path, "rb");
	assert(file);
	std::vector<uint8_t> data(1 << 20);
	const auto size = (uint32_t)fread(data.data(), 1, data.size(), file);
	assert(feof(file));
	fclose(file);
	uint32_t css, ucode, rsa, ver;
	assert(hucLayout(data.data(), size, &css, &ucode, &rsa, &ver));
	assert((ver & 0xffffff) == version && ucode == code && rsa == 384);
	assert(!hucLayout(data.data(), css + 128 + code + 383, &css, &ucode, &rsa, &ver));
	const uint32_t base = xeGucBase(size);
	assert(!(base & 0x3fff) && xeHucFits(base, code));
	assert(xeHucFits(base | 3, code) && !xeHucFits((base - 0x4000) | 3, code));
	memset(data.data() + 4, 0xff, 4);
	assert(!hucLayout(data.data(), size, &css, &ucode, &rsa, &ver));
	printf("%s HuC %u.%u.%u ucode %u RSA %u\n", path, version >> 16, version >> 8 & 255, version & 255, code, rsa);
}

static void checkWa(const XePlatformDesc *d, bool gt1, uint32_t flags, std::initializer_list<uint32_t> keys) {
	const auto wa = xeGucWa(d->graphicsVerx100, d->mediaVerx100, gt1);
	assert(wa.flags == flags && wa.bytes == keys.size() * 4);
	unsigned i = 0;
	for (auto key : keys) assert(wa.klvs[i++] == key << 16);
}

int main() {
	firmware("firmware/mtl_huc_gsc.bin", 0x080504, 558656);
	firmware("firmware/bmg_huc.bin", 0x08020a, 579776);
	assert(xeGucBase(0) == 0x4000);
	assert(xeHucFits(0x8003, 0x4000 - 128) && !xeHucFits(0x8003, 0x4000 - 127));
	const auto m = xePlatformFind(0x7d55), b = xePlatformFind(0xe20b);
	assert(m && b && m->maxGtPerTile == 2 && b->maxGtPerTile == 2);
	assert(xeMediaUc(1, m->mediaVerx100) && !xeMediaUc(0, m->mediaVerx100));
	assert(!xeMediaUc(1, b->mediaVerx100) && !xeMediaUc(0, b->mediaVerx100));
	assert(xeGucMmioSuccess(0xf0000000) && !xeGucMmioSuccess(~0u) && !xeGucMmioSuccess(0xe0000000));
	checkWa(m, false, (1u << 22) | (1u << 11), {0x9002, 0x900b});
	checkWa(m, true, 1u << 22, {0x9002, 0x900b});
	checkWa(b, false, 1u << 11, {0x9005, 0x9007, 0x9009, 0x900b});
	checkWa(b, true, 0, {0x900b, 0x900e});
	assert(xeMediaCctl(m->mocsUcIndex) == 0x3f7e0912 && xeMediaCctl(b->mocsUcIndex) == 0x3f7e0306);
	const uint64_t pat2 = (2ull << 52) | 0x123001, pat3 = (3ull << 52) | 0x123001;
	assert(xeGgttSystemPte(1271, 0x123000) == pat3 && xeGgttSystemPte(1271, 0x123000, true) == pat2);
	assert(xeGgttSystemPte(2001, 0x123000) == pat2 && xeGgttSystemPte(2001, 0x123000, true) == pat3);
	XeGopSpan span{mEaG + 0x2000, mEaG + 0x3000};
	assert(!span.bootstrap(xeLayout(1271)) && xeMediaBootstrapOverlaps(span));
	span = {fwG, fwG + 4096};
	assert(span.bootstrap(xeLayout(1271)) && !xeMediaBootstrapOverlaps(span));
	assert(!xeMediaBootstrapOverlaps({mAdsG - 4096, mAdsG}));
	assert(xeMediaBootstrapOverlaps({mAdsG, mAdsG + 4096}));
	assert(!xeMediaBootstrapOverlaps({mEaG + 0x3000, mEaG + 0x4000}));
	for (auto cls : {DRM_XE_ENGINE_CLASS_VIDEO_DECODE, DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE}) {
		assert(xeQueueGtValid(cls, 1, 2));
		assert(!xeQueueGtValid(cls, 0, 2) && !xeQueueGtValid(cls, 1, 1));
	}
	for (auto cls : {DRM_XE_ENGINE_CLASS_RENDER, DRM_XE_ENGINE_CLASS_COPY, DRM_XE_ENGINE_CLASS_COMPUTE, DRM_XE_ENGINE_CLASS_VM_BIND}) {
		assert(xeQueueGtValid(cls, 0, 1) && xeQueueGtValid(cls, 0, 2));
		assert(!xeQueueGtValid(cls, 1, 2));
	}
	assert(!xeHucLoadSuccess(~0u) && xeHucLoadSuccess(1) && !xeHucLoadSuccess(0));
	drm_xe_gt gt{};
	xeGtIp(gt, 0x03400008, 1300);
	assert(gt.ip_ver_major == 13 && gt.ip_ver_minor == 0 && gt.ip_ver_rev == 8);
	for (auto gmd : {0u, ~0u, 0x03404000u}) {
		xeGtIp(gt, gmd, 1301, 1);
		assert(gt.ip_ver_major == 13 && gt.ip_ver_minor == 1 && gt.ip_ver_rev == (gmd == 0x03404000 ? 0 : 1));
	}
	puts("M4a media checks passed");
}
