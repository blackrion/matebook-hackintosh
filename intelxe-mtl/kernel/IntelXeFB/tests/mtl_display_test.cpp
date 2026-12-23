// SPDX-License-Identifier: MIT
// c++ -std=c++17 -I.. mtl_display_test.cpp && ./a.out
#include "IntelXeUma.h"
#include "IntelXeBacklight.h"
#include "IntelXeEdidHpd.h"
#include <cassert>
#include <initializer_list>
#include <cmath>
#include <cstdio>
#include <cstring>

static void gop() {
	using namespace intelxeuma;
	assert(display14(14u << 22) && !display14((14u << 22) | (1 << 14)) && !display14(~0u));
	assert(intelxehpd::auxIndexForDdiSelect(1) == 0);
	constexpr uint64_t bar = 1ull << 32, base = 10ull << 20;
	uint64_t pages[] = {base + 3, base + 4099, base + 8195};
	Surface out;
	auto valid = [&](uint32_t live = 0x8001, uint64_t psmi = 0, uint64_t bytes = 64 << 20) {
		return adopt(0x8002, live, 8193, bar, bytes, 0x1c0, 2 << 7, psmi,
		             [&](uint32_t addr) { return pages[(addr - 0x8000) / 4096]; }, out);
	};
	assert(valid() && out.dpa == base && out.phys == bar + base && out.flags == 3);
	assert(!valid(0x9000) && !valid(~0u) && !valid(0x8000, bar + base + 8192));
	assert(!valid(0x8000, 0, 9 << 20));
	for (auto &p : pages) {
		for (unsigned bit : {1u, 2u, 4096u}) {
			p ^= bit;
			assert(!valid());
			p ^= bit;
		}
	}
	for (auto &p : pages) p &= ~2ull;
	assert(!valid());
	for (auto &p : pages) p = p - (4 << 20) + 2;
	assert(!valid());
	for (auto &p : pages) p += 30 << 20;
	assert(!valid());
	assert(fits(true, 3072, 2048, 12288, 12288 * 2048));
	assert(!fits(true, 3071, 2048, 12288, 12288 * 2048));
	assert(!fits(true, 2880, 1921, 11520, 11520 * 1921));
	assert(fits(false, 2880, 1921, 11520, 11520 * 1921));
	assert(stride(11520, true) == 90 && stride(11520, false) == 180);
	assert(control(0x80000000, true) == 0x80001400 && control(0x80001400, false) == 0x80000000);
	assert(displayPte(true, base, 3) == (base | 1 | (3ull << 52)));
	assert(displayPte(false, base, 3) == base + 3);
	assert(dmaRange((1ull << 46) - 4096, 4096));
	assert(!dmaRange(1ull << 46, 4096) && !dmaRange(4097, 4096) && !dmaRange(base, 0));
}

static void edidSize() {
	using intelxeuma::edidImageMm;
	uint8_t edid[128] = {};
	uint16_t wMm = 0, hMm = 0;
	assert(!edidImageMm(nullptr, 128, wMm, hMm));
	assert(!edidImageMm(edid, 128, wMm, hMm));
	edid[21] = 0x1e;
	assert(!edidImageMm(edid, 128, wMm, hMm));
	edid[22] = 0x14; // EDO142
	assert(!edidImageMm(edid, 127, wMm, hMm));
	assert(edidImageMm(edid, 128, wMm, hMm) && wMm == 300 && hMm == 200);
	edid[21] = 0;
	assert(!edidImageMm(edid, 128, wMm, hMm));
}

static void panel() {
	using namespace intelxebl;
	const bool internal = internalPanel(true, 0, true);
	assert(internal && publishBacklight(internal, false, true));
	assert(!publishBacklight(internal, true, true) && !publishBacklight(internal, false, false));
	uint32_t type = 99, primary = 99, extended = 99, display = 99;
	bool excluded[] = {internalPanel(false, 0, true), internalPanel(true, 1, true),
	                   internalPanel(true, -1, true), internalPanel(true, 0, false)};
	for (bool other : excluded) {
		assert(!publishBacklight(other, false, true));
		assert(!appleSense(other, 0, &type, &primary, &extended, &display));
	}
	assert(!appleSense(internal, 1, &type, &primary, &extended, &display));
	assert(!appleSense(internal, -1, &type, &primary, &extended, &display));
	assert(type == 99 && primary == 99 && extended == 99 && display == 99);
	assert(appleSense(internal, 0, nullptr, nullptr, nullptr, &display) && display == 2);
	assert(appleSense(internal, 0, nullptr, nullptr, nullptr, nullptr));
	assert(appleSense(internal, 0, &type, &primary, &extended, &display));
	assert(!type && !primary && !extended && display == 2);
	uint8_t regs[0x730] = {};
	unsigned writes = 0, fail = 0;
	auto aux = [&](uint32_t addr, uint8_t *b, uint32_t n, bool write) {
		assert(addr + n <= sizeof regs);
		if (addr == fail) return false;
		if (write) { ++writes; memcpy(regs + addr, b, n); }
		else memcpy(b, regs + addr, n);
		return true;
	};
	uint8_t edid[256] = {};
	edid[128] = 2; edid[130] = 9; edid[132] = 0xe4; edid[133] = 6; edid[136] = 96;
	assert(peakNits(edid, 256) == 400 && !peakNits(edid, 128));
	edid[130] = 8;
	assert(!peakNits(edid, 256));
	Panel p;
	assert(!p.probe(aux) && !p.write(aux, 1) && !writes);
	regs[0x340] = 2;
	assert(!p.probe(aux));
	regs[0x341] = 16;
	regs[0x342] = 1;
	regs[0x344] = 0x81;
	assert(p.probe(aux, 600) && p.intel && !p.active && p.raw == p.maximum && !writes);
	assert(p.write(aux, 261) && p.active && writes == 2 && regs[0x344] == 0x91);
	writes = 0;
	regs[0x357] = 123;
	assert(p.probe(aux, 600) && p.intel && p.active && p.raw == 261 && p.maximum == 600 && !writes);
	assert(p.write(aux, 513) && regs[0x354] == 1 && regs[0x355] == 2 && !regs[0x357]);
	assert(regs[0x344] == 0x91 && writes == 1 && !p.write(aux, 601));
	uint32_t actual = 0;
	assert(p.readLevel(aux, actual) && actual == 513 && writes == 1);
	fail = 0x354;
	assert(!p.readLevel(aux, actual) && actual == 513 && writes == 1);
	fail = 0;
	regs[0x700] = 3; regs[0x701] = 1; regs[0x702] = 6;
	regs[0x720] = 0xa1; regs[0x721] = 0x44;
	regs[0x724] = 12;
	fail = 0x354;
	writes = 0;
	assert(p.probe(aux) && !p.intel && !p.active && p.raw == p.maximum && !writes);
	assert(p.write(aux, 785) && p.active && writes == 2 && regs[0x721] == 0x46);
	assert(p.probe(aux) && !p.intel && p.maximum == 4095 && p.raw == 785);
	assert(p.write(aux, 0xabc) && regs[0x722] == 10 && regs[0x723] == 0xbc);
	assert(regs[0x720] == 0xa1 && regs[0x721] == 0x46);
	regs[0x702] = 2;
	assert(p.probe(aux) && p.maximum == 255 && p.write(aux, 0) && !regs[0x722] && regs[0x723] == 0xbc);
	writes = 0;
	assert(p.probe(aux) && !p.active && p.raw == 255 && !writes);
	regs[0x701] = 0;
	assert(!p.probe(aux) && !p.maximum);
	for (unsigned max : {255u, 400u, 4095u, 65535u}) {
		assert(!level(0, max) && !slider(0, max) && level(1024, max) == max);
		for (unsigned i = 1; i <= 1024; i++) {
			unsigned v = level(i, max);
			assert(v >= level(i - 1, max) && v * 20 >= max && v <= max);
			assert(level(slider(v, max), max) == v);
			assert(fabs(v - max * (0.05 + 0.95 * pow(i / 1024., 2.2))) < 1.6);
		}
	}
}
static void cursorDdb() {
	using intelxeuma::cursorDdbSplit;
	uint32_t plane, cursor;
	assert(cursorDdbSplit(0x07ff0000, 0, 32, plane, cursor));
	assert(plane == 0x07df0000 && cursor == 2016 && cursor + 31 == 2047);
	assert(cursorDdbSplit(0x03df0008, 0, 32, plane, cursor));
	assert(plane == 0x03df0008 && cursor == 992);
	assert(cursorDdbSplit(0x03ff0000, 0, 512, plane, cursor));
	assert(plane == 0x01ff0000 && cursor == 512);
	assert(!cursorDdbSplit(0x03ff0000, 0, 513, plane, cursor));
	assert(!cursorDdbSplit(0x07ff0000, 1, 32, plane, cursor));
	assert(!cursorDdbSplit(0x07ff0001, 0, 32, plane, cursor));
	assert(!cursorDdbSplit(0x08000000, 0, 32, plane, cursor));
	assert(!cursorDdbSplit(0x07ff0000, 0, ~0u, plane, cursor));
}

int main() { cursorDdb(); gop(); edidSize(); panel(); puts("MTL display checks passed"); }
