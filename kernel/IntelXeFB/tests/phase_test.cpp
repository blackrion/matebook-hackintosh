// SPDX-License-Identifier: MIT
#include "../IntelXeFBPacing.h"
#include <assert.h>

int main()
{
	unsigned reads = 0;
	auto stamp = [&] { assert(!(reads & 1)); return reads++ ? 8400u : 67u; };
	auto now = [&] { assert(reads & 1); return reads++ == 1 ? 8399u : 8403u; };
	assert(intelxepace::phaseUs(stamp, now, 0) == ~0u && !reads);
	assert(intelxepace::phaseUs(stamp, now, 8333333) == 3 && reads == 4);
	auto steady = [](uint32_t s, uint32_t n) {
		return intelxepace::phaseUs([=] { return s; }, [=] { return n; }, 8333333);
	};
	assert(steady(100, 123) == 23);
	assert(steady(0xfffffffeu, 2) == 4);
	assert(steady(1, 16667) == 16666);
	assert(steady(1, 16668) == ~0u);
	puts("phase PASS");
}
