// SPDX-License-Identifier: MIT
#include "xe_bcs_gen125.h"
#include <cassert>
#include <cstdio>

int main() {
	using namespace XeBcs;
	for (unsigned bits = 0; bits < 16; ++bits) {
		auto allowed = [&](Layout l, uint64_t n, uint64_t cap, uint64_t pages) {
			return linearReadback(bits & 1, bits & 2, bits & 4, bits & 8, l, n, cap, pages);
		};
		assert(allowed({}, 468 * 1024, 576 * 1024, 468 * 1024) == (bits == 15));
		assert(allowed({}, 1 << 20, 1 << 20, 1 << 20) == (bits == 15));
		assert(!allowed({}, 0, 4096, 0));
		assert(!allowed({}, 4095, 4096, 4095));
		assert(!allowed({}, 8192, 4096, 8192));
		assert(!allowed({}, 4096, 8192, 8192));
		assert(!allowed({}, 2 << 20, 2 << 20, 2 << 20));
		assert(!allowed({tile4, 128, 4, 32, 32, 128}, 4096, 4096, 4096));
		assert(!allowed({0, 256, 4, 32, 32, 128}, 4096, 8192, 4096));
		assert(!allowed({0, 0, 0, 1, 0, 0}, 4096, 4096, 4096));
	}
	puts("UMA linear: only drained, reserved, whole, coherent legacy mirrors take the bounded path");
}
