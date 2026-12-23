#include "../xe_batch2.hpp"
#include "../xe_segments.hpp"
#include <assert.h>
using namespace XeBatch;

static void leaves() {
	assert(!migration(false, false) && !migration(false, true) && !migration(true, true));
	assert(migration(true, false));
	unsigned fences = 0, lines = 0;
	uintptr_t last = 0;
	auto flush = [&](uintptr_t p, uintptr_t n) {
		assert(!(p % 64) && !(n % 64) && p / 4096 == (p + n - 1) / 4096);
		last = p; lines += unsigned(n / 64); ++fences;
	};
	auto walk = [&](uintptr_t page, unsigned first, unsigned count, unsigned fail) {
		Leaves<decltype(flush)> pending(flush);
		for (unsigned i = 0; i < count; ++i) {
			if (i == fail) return false;
			pending.add(page + 8 * (first + i));
		}
		return true;
	};
	assert(!walk(4096, 0, 512, 0) && !fences);
	assert(walk(4096, 0, 512, 512) && fences == 1 && lines == 64);
	assert(walk(8192, 504, 8, 8) && fences == 2 && lines == 65 && last == 12224);
	assert(!walk(16384, 7, 32, 2));
	// Both dirty lines must be visible before rollback starts.
	assert(last == 16384 && fences == 3 && lines == 67);
	assert(walk(16384, 7, 2, 2) && fences == 4 && lines == 69);
}
static void locks() {
	assert(sameVm(0, 0, 0, 0) && sameVm(5, 7, 5, 7));
	assert(!sameVm(5, 7, 5, 8) && !sameVm(5, 7, 0, 0) && !sameVm(5, 7, 6, 7));
	for (int mode = 0; mode < 4; ++mode) {
		bool locked = true;
		int refs = 1, published = 0;
		int err = prepare([&] { assert(locked); locked = false; },
			[&] { assert(!locked); return mode != 1; }, [&] { assert(!locked); locked = true; },
			[&] { assert(locked); return mode == 2 ? 6 : mode == 3 ? 2 : 0; }, 12);
		assert(locked && err == (mode == 0 ? 0 : mode == 1 ? 12 : mode == 2 ? 6 : 2));
		if (err) --refs; else ++published;
		assert(refs == published);
	}
	Owner owner{42, 0, 100};
	uint64_t held = 0;
	int refs = 2;
	outside([&] { held += elapsed(owner, 130); auto old = owner; owner = {}; return old; },
		[&] { assert(!owner.since); --refs; }, [&](Owner old) { owner = {old.op, 2, 32000130}; });
	held += elapsed(owner, 32000180);
	assert(held == 80 && refs == 1 && owner.op == 42 && elapsed({}, 99) == 0);
	XeSegments::Histogram h{}; h.add(8333); h.add(8334); h.add(32028);
	assert(h.bins[8] == 1 && h.bins[9] == 1 && h.bins[10] == 1 && h.maxUs == 32028);
}
int main() { leaves(); locks(); }
