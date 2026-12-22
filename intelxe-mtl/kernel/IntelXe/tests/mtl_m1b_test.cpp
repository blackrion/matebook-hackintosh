// SPDX-License-Identifier: MIT
// c++ -std=c++17 -I.. mtl_m1b_test.cpp ../xe_platform.cpp ../xe_uapi_args.cpp
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "xe_m1a.h"
#include "xe_m1b.h"
#include "xe_uapi_args.h"
#include "xe_waaudit.h"
#include "xe_preempt.h"
#include "xe_tlbinring.h"
#include "lrc.h"

static void topology() {
	assert(xeComputeFuses(1271, 0x231, 0xfe, 1) == 1);
	assert(!xeComputeFuses(1271, 0x10231, 0, 1));
	assert(!xeComputeFuses(1271, 0x231, 0xfe, 0));
	assert(!xeComputeFuses(1249, ~0u, ~0ull, 1));
	assert(xeComputeFuses(1255, 0, 0x80000100, 0xf) == 0xa);
	assert(xeComputeFuses(1255, 0, 0x10000, 5) == 4);
	assert(xeComputeFuses(2001, 0x1b0231, 0, 0xf) == 0xb);
	assert(xeComputeFuses(2001, 0x1b0231, ~0ull, 3) == 3);
	assert(!xeComputeFuses(2001, 0x231, 0xfe, 1));

	assert(xeEuType(1270) == DRM_XE_TOPO_EU_PER_DSS);
	assert(xeEuType(2001) == DRM_XE_TOPO_SIMD16_EU_PER_DSS);
	for (unsigned f = 0; f < 256; ++f) {
		uint32_t mask = xeEuMask(1270, 0xffffff00 | f);
		assert(mask < 65536);
		for (unsigned i = 0; i < 16; ++i) assert(((mask >> i) & 1) == ((f >> (i / 2)) & 1));
		assert(xeEuMask(2001, f | 0x8000) == (f | 0x8000));
	}
	assert(xeL3Mask(1270, 0xffff00f5, 0x10) == 0x303);
	assert(xeL3Mask(1270, 0x9, 0x20) == 0xc00c);
	assert(xeL3Mask(1270, 15, 0x30) == 0xffff);
	assert(xeL3Mask(1270, 15, 0xffffff8f) == 0);
	assert(xeL3Mask(1270, 1, 0x40) == 0x30);
	assert(xeL3Mask(2001, 0x800500af, ~0u) == 0xa000000000000a0aull);
	drm_xe_gt gt{};
	xeGtIp(gt, 12u << 22 | 70 << 14 | 0xff, 2001);
	assert(gt.ip_ver_major == 12 && gt.ip_ver_minor == 70 && gt.ip_ver_rev == 63);
	for (auto gmd : {0u, ~0u}) {
		xeGtIp(gt, gmd, 1301);
		assert(gt.ip_ver_major == 13 && gt.ip_ver_minor == 1 && !gt.ip_ver_rev);
	}
}

static void memory() {
	const auto m = xePlatformFind(0x7d55), b = xePlatformFind(0xe20b);
	assert(!xeConfigHints(1270));
	for (auto cls : {0, 1, 4}) assert(xeStateCachePropertyCheck(1270, cls) == EINVAL);
	assert(!xeStateCachePropertyCheck(2001, 0));
	assert(xeStateCachePropertyCheck(2001, 4) == EOPNOTSUPP);
	assert(xeConfigHints(2001) == (DRM_XE_QUERY_CONFIG_FLAG_HAS_DISABLE_STATE_CACHE_PERF_FIX |
		DRM_XE_QUERY_CONFIG_FLAG_HAS_NO_COMPRESSION_HINT));
	drm_xe_gem_create g{};
	g.cpu_caching = DRM_XE_GEM_CPU_CACHING_WC;
	g.size = 4096;
	for (g.placement = 1; g.placement <= 3; ++g.placement) {
		assert(xeGemCreateCheck(g, xePlatformMemRegionMask(m), 1270) == (g.placement == 1 ? 0 : EINVAL));
		assert(xeMemUserRegion(m, g.placement) == XE_MEM_SYSTEM);
		assert(!xeGemCreateCheck(g, xePlatformMemRegionMask(b), 2001));
	}
	for (auto t : {1u, 0x80012345u, ~0u}) {
		auto wc = xeMmapOffset(t, xeSystemBoWC(m, true));
		assert((wc & INTELXE_MMAP_WC) && xeMmapType(wc) == t);
		assert(wc == xeMmapOffset(t, true)); // BMG VRAM cookie
		auto wb = xeMmapOffset(t, xeSystemBoWC(m, false));
		assert(!(wb & INTELXE_MMAP_WC) && xeMmapType(wb) == t);
		assert(wb == xeMmapOffset(t, xeSystemBoWC(b, true)));
	}
}

static void submission() {
	assert(xeRenderFlush0(1270) == 0x200 && xeRenderFlush0(2001) == 0xa00);
	for (int i = 0; i < 8; ++i) for (bool lite : {false, true}) {
		assert(xeTlbOpBits(1270, lite, i) == 0x80000000);
		assert(xeTlbOpBits(2001, lite, i) == (((i & 1) ? 0u : 0x80000000u) |
			((i & 4) ? 0 : (i & 2) || lite ? 256 : 0)));
	}
	assert(xeTlbInvalOp(kXeTlbInvalGuc) == 0x80000003);
	uint32_t s[12]{};
	assert(xeSemWaitGte(s, 0, 0x10000, 42) == 5 && s[1] == 42 && s[2] == 0x10000);
	for (auto cls : {0, 4}) {
		assert(xeNonprivSlots(1270, cls, s) == 3);
		assert(s[0] == 0x5000dafc && s[1] == 0x5000db01 && s[2] == 0x4000db1c);
	}
	assert(!xeNonprivSlots(1270, 1, s));
	assert(xeNonprivSlots(2001, 0, s) == 5 && s[0] == 0x6210 && s[1] == 0x62a8);
	assert(xeNonprivSlots(2001, 4, s) == 3 && xeNonprivSlots(2001, 2, s) == 9);
	assert(xeMtlSampler.reg == 0xe18c && xeMtlSampler.bits == 1);
	assert(xeMtlEngineWas[0].bits == 512 && xeMtlEngineWas[1].bits == 8 && xeMtlEngineWas[2].bits == 2);
	assert(xeMtlGtWas[0].reg == 0xcf30 && xeMtlGtWas[1].reg == 0x8718 && xeMtlLrcWa.reg == 0x7004);

	uint32_t r[1024]{};
	lrcSetOffsets(r, xeLrcOffsets(1270, 0), 0x2000);
	assert(xeLayout(1270).render == 14 * 4096);
	assert(r[kXeCtxTimestampUdw-1] == 0x228c && r[kXeCtxTimestamp-1] == 0x23a8);
	assert(r[kXeCtxBbPerCtxPtr-1] == 0x21c0 && r[kXeCtxCsIndirectCtx-1] == 0x21c4);
	r[kXeCtxTimestampUdw] = r[CTX_ASID] = 123;
	xeLrcFromDefault(r, 1270);
	xeLrcRoot(r, 0x12345001, false, 1);
	assert(r[kXeCtxTimestampUdw] == 123 && r[CTX_ASID] == 123 && r[CTX_PDP0_LDW] == 0x12345001);
	assert(!xeCtxGpgpuLevel(r) && r[kXeCtxContextControl] == kXeCtxCtrlFromDefault);
	uint32_t svg[xeSvgStateDwords()];
	assert(xeSvgStateEmit(svg, xeSvgStateDwords(), 1270) == xeSvgStateDwords());
	assert(xeWa14019789679({1270, 0, false}, 0) && !xeWmtpLrc({1270, 0, false}, 0, ~0u));
}
int main() {
	topology();
	memory();
	submission();
	puts("mtl_m1b_test passed");
}
