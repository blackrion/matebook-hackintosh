// SPDX-License-Identifier: MIT
#include "../IntelXeFBScale.h"
#include <assert.h>
#include <stdio.h>

int main()
{
	using namespace intelxescale;
	assert(!allowDebugMode(true));  // UMA must use setDisplayMode for every mode ID.
	assert(allowDebugMode(false));  // BMG retains direct plane testing.
	constexpr PlaneSize modes[] = {{2880, 1920}, {3072, 2048}, {3360, 2240}, {3456, 2304}};
	constexpr uint64_t bytes = 11520ull * 1920;
	static_assert(sizeof(umaCanvases) / sizeof(*umaCanvases) == 3, "driver mode count");
	for (unsigned i = 1; i < 4; ++i) {
		assert(umaCanvases[i-1].w == modes[i].w && umaCanvases[i-1].h == modes[i].h);
		assert(!gpuScaled(kGpuScaler, modes[i].w, modes[i].h, 2880, 1920, false));
	}
	for (auto from : modes) for (auto to : modes) {
		const auto plane = [](PlaneSize s) {
			bool gpu = umaGpuScaled(s.w, s.h, 2880, 1920, false);
			assert(gpu == (s.w != 2880));
			return planeSize(false, gpu, s.w, s.h, 2880, 1920);
		};
		auto a = plane(from), b = plane(to);
		assert(a.w == b.w && a.h == b.h && b.w == 2880 && b.h == 1920);
		assert(nativeResource(b.w, b.h, 11520, 0x4000800000ull, true, bytes));
		if (to.w > b.w) assert(!nativeResource(to.w, to.h, to.w * 4, 1, true, bytes));
	}
	assert(!umaGpuScaled(0, 2048, 2880, 1920, false));
	assert(!umaGpuScaled(3072, 2047, 2880, 1920, false));
	assert(!umaGpuScaled(3072, 2048, 2880, 1920, true));
	assert(!umaGpuScaled(3072, 2048, 1920, 1080, false));
	assert(!nativeResource(2880, 1920, 11520, 0, true, bytes));
	assert(!nativeResource(2880, 1920, 11520, 1, false, bytes));
	assert(!nativeResource(2880, 1920, 11520, 1, true, bytes - 1));
	assert(!nativeResource(2880, 1920, 11519, 1, true, bytes));
	assert(!nativeResource(UINT32_MAX, 1, 64, 1, true, bytes));
	assert(!nativeResource(2880, 0, 11520, 1, true, bytes));
	puts("PASS: 16 UMA transitions, BMG policy and invalid resources");
}
