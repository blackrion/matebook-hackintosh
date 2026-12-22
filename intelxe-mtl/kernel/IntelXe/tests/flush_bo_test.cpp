// SPDX-License-Identifier: MIT
// c++ -std=c++17 -Wall -Wextra -Werror -I.. flush_bo_test.cpp
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include "xe_flush.h"

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); std::abort(); } } while (0)

static void check(uintptr_t start, size_t len, std::initializer_list<uintptr_t> expected) {
	auto next = expected.begin();
	const bool visited = xeVisitBoLines(start, len, [&](uintptr_t line) {
		CHECK(next != expected.end() && *next == line);
		++next;
	});
	CHECK(next == expected.end());
	CHECK(visited == (expected.size() != 0));
}

int main() {
	constexpr uint32_t bit = 1u << 23;
	CHECK(!xeHasClflushopt(6, bit));
	CHECK(!xeHasClflushopt(7, ~bit));
	CHECK(xeHasClflushopt(7, bit));
	CHECK(xeHasClflushopt(32, bit));

	XePlatformDesc plat{};
	plat.platform = XE_METEORLAKE;
	CHECK(xeUseBoClflushopt(&plat, true));
	CHECK(!xeUseBoClflushopt(&plat, false));
	CHECK(!xeUseBoClflushopt(nullptr, true));
	plat.isDgfx = true;
	CHECK(!xeUseBoClflushopt(&plat, true));
	plat.platform = XE_BATTLEMAGE;
	CHECK(!xeUseBoClflushopt(&plat, true));
	plat.isDgfx = false;
	plat.platform = XE_LUNARLAKE;
	CHECK(!xeUseBoClflushopt(&plat, true));

	check(0, 64, {});
	check(65, 0, {});
	check(127, 1, {64});
	check(64, 64, {64});
	check(127, 2, {64, 128});
	check(65, 128, {64, 128, 192});
	check(4095, 2, {4032, 4096});
	check(0xffffff8000000fffULL, 2, {0xffffff8000000fc0ULL, 0xffffff8000001000ULL});
	check(UINTPTR_MAX - 64, 65, {UINTPTR_MAX - 127, UINTPTR_MAX - 63});
	check(UINTPTR_MAX, 2, {});
}
