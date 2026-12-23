// SPDX-License-Identifier: MIT
// Private device-query implementation. Include after putUser and the resource
// counters so size probes and failed copies take the same snapshot as reads.
#pragma once

template <typename T> static int answer(drm_xe_device_query *q, const T *data, uint32_t size) {
	if (q->size == 0) {
		q->size = size;
		return 0;
	}
	if (q->size != size) return EINVAL;
	return putUser(q->data, data, size);
}

static int queryMemRegions(drm_xe_device_query *q) {
	// xe_query.c query_mem_regions: system memory used = GPU BOs in system memory (TTM TT usage); VRAM total =
	// the usable size, used including the kernel's own reservation below vramUserStart.
	// lnl: the VRAM region only on a device that has one (xeMemQueryRegions, xe_memregion.h): always on BMG
	struct Header { uint32_t num_mem_regions, pad; };
	static_assert(sizeof(Header) == sizeof(drm_xe_query_mem_regions));
	struct { Header h; drm_xe_mem_region m[2]; } r = {};
	static_assert(sizeof(r) == sizeof(r.h) + 2 * sizeof(drm_xe_mem_region), "the answer below is sizeof(r) on BMG");
	r.h.num_mem_regions = xeMemQueryRegions(gXePlat);
	r.m[0] = {};
	r.m[0].mem_class = DRM_XE_MEM_REGION_CLASS_SYSMEM;
	r.m[0].instance = 0;
	r.m[0].min_page_size = 0x1000;
	r.m[0].total_size = gSysTotal;
	r.m[0].used = gSysUsed > 0 ? (uint64_t)gSysUsed : 0;
	if (r.h.num_mem_regions > 1) {
		r.m[1].mem_class = DRM_XE_MEM_REGION_CLASS_VRAM;
		r.m[1].instance = 1;
		r.m[1].min_page_size = 0x1000;
		r.m[1].total_size = vramEnd;   // includes the kernel's reservation below vramUserStart, counted as used
		IOLockLock(gResLock);
		r.m[1].used = gVramUsed + vramUserStart;
		r.m[1].cpu_visible_used = gVisibleUsed + vramUserStart;
		IOLockUnlock(gResLock);
		r.m[1].cpu_visible_size = vramVisible;
	}
	return answer(q, &r, (uint32_t)(sizeof(r.h) + r.h.num_mem_regions * sizeof(drm_xe_mem_region)));
}
