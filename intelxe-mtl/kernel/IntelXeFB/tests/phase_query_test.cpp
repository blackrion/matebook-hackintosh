#include "../IntelXePhaseQuery.hpp"
#include <assert.h>
using namespace intelxepace;
int main() {
	for (int mode = 0; mode <= 6; ++mode) {
		bool locked = false;
		unsigned releases = 0, reads = 0;
		auto release = [&] { assert(locked); locked = false; ++releases; };
		if (beginQuery([&] { locked = mode != 0; return locked; }, [&] {
			assert(locked);
			return queryAccessible(mode == 1, mode == 2, mode != 3, mode == 4 ? -1 : mode == 5 ? 4 : 3);
		}, release)) {
			assert(locked); ++reads; release();
		}
		assert(!locked && releases == (mode != 0) && reads == (mode == 6));
	}
	const unsigned frames[][4] = {{7,7,0,0}, {7,8,8,8}, {7,8,8,9}, {~0u,0,0,0}};
	const unsigned expected[] = {7,8,~0u,0};
	for (unsigned i = 0; i < 4; ++i) {
		unsigned count = 0, samples = 0, number = 42;
		auto result = queryPhase([&] { assert(count < 4); return frames[i][count++]; },
			[&] { assert(count & 1); return 100u; }, [&] { return 100u + ++samples; }, 8333333, number);
		assert(number == expected[i] && count == (i ? 4u : 2u));
		assert(samples == count / 2 && result.us == samples);
	}
	unsigned number = 5;
	auto invalid = queryPhase([] { return 2u; }, [] { return 0u; }, [] { return 90000u; }, 8333333, number);
	assert(invalid.us == ~0u && number == ~0u);
}
