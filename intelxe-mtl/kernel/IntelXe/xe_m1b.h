// SPDX-License-Identifier: MIT
#pragma once
#include <sys/errno.h>
#include "uapi/xe_drm.h"
#include "uapi/intelxe_mmap.h"
#include "xe_tlbinval.h"

// xe_gt_topology.c, Xe-LPG and Xe2
static inline uint16_t xeEuType(uint32_t gfx) {
	return gfx >= 2000 ? DRM_XE_TOPO_SIMD16_EU_PER_DSS : DRM_XE_TOPO_EU_PER_DSS;
}
static inline uint32_t xeEuMask(uint32_t gfx, uint32_t fuse) {
	if (gfx >= 2000) return fuse;
	uint32_t mask = 0;
	for (unsigned i = 0; i < 8; ++i)
		if (fuse & (1u << i)) mask |= 3u << (2 * i);
	return mask;
}
static inline uint64_t xeL3Mask(uint32_t gfx, uint32_t fuse3, uint32_t fuse4) {
	const uint32_t nodes = gfx >= 2000 ? fuse3 >> 16 : fuse3 & 15;
	// MTL MEML3_EN selects nodes. GT_L3_EXC[6:4] enables bank pairs.
	const uint64_t pattern = gfx >= 2000 ? (fuse3 >> 4) & 15 : xeEuMask(gfx, (fuse4 >> 4) & 7);
	uint64_t mask = 0;
	for (unsigned i = 0; i < 16; ++i)
		if (nodes & (1u << i)) mask |= pattern << (4 * i);
	return mask;
}
static inline void xeGtIp(drm_xe_gt &gt, uint32_t gmd, uint32_t fallback, uint16_t fallbackRev = 0) {
	const bool valid = (gmd >> 22) && gmd != ~0u;
	gt.ip_ver_major = valid ? gmd >> 22 : (uint16_t)(fallback / 100);
	gt.ip_ver_minor = valid ? (gmd >> 14) & 255 : fallback % 100;
	gt.ip_ver_rev = valid ? gmd & 63 : fallbackRev;
}
static inline uint64_t xeConfigHints(uint32_t gfx) {
	return gfx >= 2000 ? DRM_XE_QUERY_CONFIG_FLAG_HAS_NO_COMPRESSION_HINT |
		DRM_XE_QUERY_CONFIG_FLAG_HAS_DISABLE_STATE_CACHE_PERF_FIX : 0;
}
static inline int xeStateCachePropertyCheck(uint32_t gfx, uint16_t cls) {
	if (!(xeConfigHints(gfx) & DRM_XE_QUERY_CONFIG_FLAG_HAS_DISABLE_STATE_CACHE_PERF_FIX)) return EINVAL;
	return cls == DRM_XE_ENGINE_CLASS_RENDER ? 0 : EOPNOTSUPP;
}
// xe_ring_ops.c emit_render_cache_flush. Untyped dataport flush is reliable from Xe2.
static inline uint32_t xeRenderFlush0(uint32_t gfx) {
	return (1u << 9) | (gfx >= 2000 ? 1u << 11 : 0);
}
// MTL has no ASID. Always use FULL, HEAVY and FLUSH_CACHE there.
static inline uint32_t xeTlbOpBits(uint32_t gfx, bool lite, int knob) {
	if (gfx < 2000) return xeTlbInvalOp(kXeTlbInvalFull);
	const bool useLite = !(knob & 4) && ((knob & 2) || lite);
	return ((knob & 1) ? 0u : 1u << 31) | (useLite ? 1u << 8 : 0u);
}

struct XeMtlWa { uint32_t reg, bits; };
static constexpr XeMtlWa xeMtlGtWas[] = {
	{0xcf30, 1u << 3},  // Wa_14018575942 COMP_MOD_CTRL FORCE_MISS_FTLB
	{0x8718, 1u << 23}, // Wa_22016670082 SQCNT1 ENFORCE_RAR
};
static constexpr XeMtlWa xeMtlEngineWas[] = {
	{0xe49c, 1u << 9}, // Wa_14017856879 ROW_CHICKEN3 DIS_FIX_EOT1_FLUSH
	{0xe5f0, 1u << 3}, // Wa_14015150844 XEHP_HDC_CHICKEN0 DIS_ATOMIC_CHAINING_TYPED_WRITES
	{0xe4f4, 1u << 1}, // Wa_14020495402 ROW_CHICKEN2 DISABLE_TDL_SVHS_GATING
};
// xe_tuning.c render engine, SAMPLER_MODE INDIRECT_STATE_BASE_ADDR_OVERRIDE
static constexpr XeMtlWa xeMtlSampler = {0xe18c, 1};
// Wa_18019271663 CACHE_MODE_1 MSAA_OPTIMIZATION_REDUC_DISABLE
static constexpr XeMtlWa xeMtlLrcWa = {0x7004, 1u << 11};

// xe_reg_whitelist.c register_whitelist and oa_whitelist, in register order.
static inline uint32_t xeNonprivSlots(uint32_t gfx, uint16_t drmClass, uint32_t *s) {
	constexpr uint32_t RD = 1u << 28, DENY = 1u << 30, RANGE_4 = 1u;   // ACCESS_RW is 0
	uint32_t n = 0;
	if (gfx >= 2000 && drmClass == 0) {
		s[n++] = 0x6210;   // FF_MODE (Wa_14024997852)
		s[n++] = 0x62a8;   // VFLSKPD (Wa_14024997852)
	}
	if (drmClass == 0 || drmClass == 4) {
		s[n++] = 0xdafc | RD | DENY;              // OAG_OASTATUS
		s[n++] = 0xdb00 | RD | RANGE_4 | DENY;    // OAG_OAHEADPTR
		s[n++] = 0xdb1c | DENY;                   // OAG_MMIOTRIGGER
	}
	if (drmClass == 2 || drmClass == 3) {
		static const uint32_t oam[3] = {0x393000, 0x394000, 0x394800};   // XE_OAM_{SAG,SCMI_0,SCMI_1}_BASE_ADJ
		for (uint32_t u = 0; u < 3; u++) {
			s[n++] = (oam[u] + 0x19c) | RD | DENY;             // OAM_STATUS
			s[n++] = (oam[u] + 0x1a0) | RD | RANGE_4 | DENY;   // OAM_HEAD_POINTER
			s[n++] = (oam[u] + 0x1d0) | DENY;                  // OAM_MMIO_TRG
		}
	}
	return n;
}
