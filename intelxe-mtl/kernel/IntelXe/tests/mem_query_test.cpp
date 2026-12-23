// SPDX-License-Identifier: MIT
#include <cassert>
#include <cerrno>
#include <cstring>
#include "xe_memregion.h"
#include "uapi/xe_drm.h"

static const XePlatformDesc *gXePlat;
static constexpr uint64_t gSysTotal = 16ull << 30, vramEnd = 8ull << 30, vramVisible = 256ull << 20;
static constexpr uint64_t vramUserStart = 0x10000, gVramUsed = 0x3000, gVisibleUsed = 0x1000;
static int64_t gSysUsed;
static int gResLock, locks, copies;
static void IOLockLock(int &lock) { assert(!lock); lock = 1; ++locks; }
static void IOLockUnlock(int &lock) { assert(lock); lock = 0; }
static int putUser(uint64_t addr, const void *data, size_t len) {
	assert(!gResLock);
	++copies;
	if (!addr) return EFAULT;
	memcpy(reinterpret_cast<void *>(addr), data, len);
	return 0;
}
#include "xe_mem_query.h"

static void check(uint16_t id, bool discrete) {
	gXePlat = xePlatformFind(id);
	assert(gXePlat && gXePlat->isDgfx == discrete);
	locks = copies = 0;
	gSysUsed = discrete ? 0x2000 : -1;
	drm_xe_device_query q = {};
	q.query = DRM_XE_DEVICE_QUERY_MEM_REGIONS;
	assert(queryMemRegions(&q) == 0);
	const uint32_t size = discrete ? 184 : 96;
	assert(q.size == size && !copies);
	--q.size;
	assert(queryMemRegions(&q) == EINVAL && !copies);
	++q.size;
	assert(queryMemRegions(&q) == EFAULT && copies == 1);
	uint64_t out[24] = {}, expected[24] = {};
	out[size / 8] = expected[size / 8] = ~0ull;
	q.data = reinterpret_cast<uintptr_t>(out);
	assert(queryMemRegions(&q) == 0 && copies == 2);
	expected[0] = discrete ? 2 : 1;
	expected[1] = 0x100000000000ull;
	expected[2] = 16ull << 30;
	expected[3] = discrete ? 0x2000 : 0;
	if (discrete) {
		expected[12] = 0x100000010001ull;
		expected[13] = 8ull << 30;
		expected[14] = 0x13000;
		expected[15] = 256ull << 20;
		expected[16] = 0x11000;
	}
	assert(!memcmp(out, expected, sizeof(out)));
	assert(!gResLock && locks == (discrete ? 4 : 0));
}
int main() { check(0x7d55, false); check(0xe20b, true); }
