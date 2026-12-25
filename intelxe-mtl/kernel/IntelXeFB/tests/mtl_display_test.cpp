// SPDX-License-Identifier: MIT
// c++ -std=c++17 -I.. mtl_display_test.cpp && ./a.out
#include "IntelXeUma.h"
#include "IntelXePanel.hpp"
#include "IntelXeCtm.hpp"
#include "IntelXeBacklight.h"
#include "IntelXeEdidHpd.h"
#include <cassert>
#include <initializer_list>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef __APPLE__
#include "IntelXeFBModeInfo.hpp"
static void modeInfo() {
	using namespace xefbmode;
	IOHardwareCursorDescriptor d;
	IOHardwareCursorInfo ci;
	uint32_t *buf = new uint32_t[cursorBytes / 4];
	for (unsigned w : {2880u, 3072u, 3360u, 3456u}) {
		memset(&d, 0xff, sizeof d); memset(&ci, 0xff, sizeof ci);
		assert(cursor(d, ci, buf, cursorBytes, w, w * 2 / 3, 2880, 1920));
		assert(d.width == 256 && d.height == 256 && d.bitDepth == 32);
		assert(d.majorVersion == kHardwareCursorDescriptorMajorVersion && d.minorVersion == kHardwareCursorDescriptorMinorVersion);
		assert(ci.majorVersion == kHardwareCursorInfoMajorVersion && ci.minorVersion == kHardwareCursorInfoMinorVersion);
		assert(!d.colorEncodings && !d.numColors && !ci.colorMap && !d.flags && !d.maskBitDepth);
		assert(d.supportedSpecialEncodings == kTransparentEncodedPixel && !d.specialEncodings[kTransparentEncodingShift]);
		assert(ci.hardwareCursorData == reinterpret_cast<UInt8 *>(buf) && !ci.cursorWidth && !ci.cursorHeight);
		memset(ci.hardwareCursorData, 0x5a, d.width * d.height * 4);
		assert(buf[65535] == 0x5a5a5a5a);
	}
	assert(!cursor(d, ci, buf, cursorBytes - 1, 3072, 2048, 2880, 1920) && !ci.hardwareCursorData);
	assert(!cursor(d, ci, nullptr, cursorBytes, 2880, 1920, 2880, 1920));
	assert(cursorLimit(1440, 2880) == 128 && cursorLimit(~0u, 2880) == 256);
	assert(!cursorLimit(0, 1920) && !cursorLimit(1920, 0));
	delete[] buf;
	assert(depths(false) == 2 && preferredDepth(false) == 0);
	assert(depths(true) == 6 && preferredDepth(true) == 1);
	for (unsigned mask = 0; mask < 32; ++mask) {
		const char *reason = packedBlock(mask & 1, mask & 2, mask & 4, mask & 8, mask & 16);
		assert(preferredDepth(!reason) == (mask == 31 ? 1 : 0));
		assert(depths(!reason) == (mask == 31 ? 6 : 2));
	}
	assert(!strcmp(packedBlock(true, true, true, true, false), "dpt"));
	// Unified displayModeFlags() contract (getInformationForDisplayMode + connectFlags + validateDetailedTiming)
	assert(displayModeFlags(false, true, true, true) == 0);
	assert(displayModeFlags(true, true, false, false) == (kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeDefaultFlag));
	assert(displayModeFlags(true, false, false, true) == (kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeAcceleratorBackedFlag));
	assert(displayModeFlags(true, false, true, false) == (kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeStretchedFlag));
	assert(displayModeFlags(true, true, false, true) == (kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeDefaultFlag | kDisplayModeAcceleratorBackedFlag));
	// Mode accelerator-backed policy: MTL UMA internal panel marks native 1440x960@2x accel-backed
	// identically to scaled HiDPI modes; BMG dGPU preserves legacy scaled-only behavior.
	assert(modeAccelBacked(true, false, false));
	assert(!modeAccelBacked(false, false, false));
	assert(modeAccelBacked(false, true, false));
	assert(modeAccelBacked(false, false, true));
	// kConnectionControllerDitherControl value contract
	assert(ditherControl(true, false) == kIODisplayDitherDisable);
	assert(ditherControl(true, true) == kIODisplayDitherDisable);
	assert(ditherControl(false, false) == kIODisplayDitherDisable);
	assert(ditherControl(false, true) == kIODisplayDitherSpatial);
	// Scaler capability: UMA advertises up+downscale for smaller HiDPI presets; BMG stays downscale-only
	assert(scalerFeatures(false) == kIOScaleCanDownSamplePixels);
	assert(scalerFeatures(true) == (kIOScaleCanDownSamplePixels | kIOScaleCanUpSamplePixels));
	// Diagnostic NVRAM writes: default off, enabled only via explicit debug boot-arg
	assert(!nvramDiagEnabled(false, false, 0));
	assert(!nvramDiagEnabled(false, true, 0));
	assert(!nvramDiagEnabled(false, true, 2));
	assert(!nvramDiagEnabled(false, false, 1));
	assert(nvramDiagEnabled(true, false, 0));
	assert(nvramDiagEnabled(false, true, 1));
	assert(nvramDiagEnabled(true, true, 0));
	assert(!strcmp(packedBlock(true, true, false, true, true), "slots"));
	unsigned id = 7, attempts = 0;
	uint32_t extension = 900;
	bool wants = true;
	recoverVariable(id, wants, extension, 3u, 3071, [&] {
		++attempts; assert(extension == 3071); return true;
	});
	assert(id == 7 && wants && extension == 3071 && attempts == 1);
	extension = 900;
	recoverVariable(id, wants, extension, 3u, 3071, [&] {
		++attempts; assert(extension == 3071); return false;
	});
	assert(id == 3 && !wants && !extension && attempts == 2);
	recoverVariable(id, wants, extension, 3u, 0, [&] { ++attempts; return true; });
	assert(id == 3 && !wants && !extension && attempts == 2);
	id = 8; wants = true; extension = 3071;
	recoverVariable(id, wants, extension, 4u, extension, [] { return false; });
	assert(id == 4 && !wants && !extension);
	const auto range = xepanel::timing(798718757, 3250, 2048, 1920, 1, 65535, 48);
	assert(range.max - range.min == 3071);
	unsigned modes[8] = {2880, 3072, 3360, 3456};
	int n = 4;
	assert(!appendVariable(modes, n, false, range) && !appendVariable(modes, n, true, {}) && n == 4);
	assert(appendVariable(modes, n, true, range) == 5 && n == 8);
	for (int i = 0; i < 4; ++i) assert(modes[i] == modes[i + 4]);
	assert(!appendVariable(modes, n, true, range) && n == 8);
	assert(inheritedRange(range, 2047, 5118, 2047) && inheritedRange(range, 2047, 2047, 2047));
	assert(!inheritedRange(range, 2047, 5119, 2047) && !inheritedRange(range, 2047, 5118, ~0u));
	assert(!inheritedRange(range, 2046, 5118, 2047) && !inheritedRange({}, 0, 0, 0));
}
#endif

static void gop() {
#ifdef __APPLE__
	modeInfo();
#endif
	for (unsigned state : {1u, 2u, 3u}) {
		xectm::Request target = {1, 1, {0x3800}};
		xectm::Request reset = {};
		xectm::Matrix identity = {};
		identity.value[0] = identity.value[5] = identity.value[10] = 0x3f800000;
		assert(xectm::convert(identity, {}, reset) && !reset.active);
		assert(xectm::mode(7, target) == 0x80000007u);
		assert(xectm::defer(target, reset, state & 1, state & 2));
		assert(target.version == 1 && !target.active && xectm::mode(7, target) == 7);
		assert(!xectm::defer(target, {1, 1, {}}, false, false) && !target.active);
	}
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

static void nativeBrightness(uint32_t maximum) {
	using namespace intelxebl;
	Target target, result;
	unsigned writes = 0, raw = 0;
	auto set = [&](Key key, unsigned value) {
		return target.apply(key, value, maximum, result, [&](uint32_t v) {
			++writes; raw = v; return true;
		});
	};
	assert(target.power == 2 && set(Key::Brightness, 831));
	assert(raw == level(831, maximum) && target.index == 831);
	unsigned previous = 0;
	for (unsigned i = 0; i <= 1024; ++i) {
		assert(set(Key::Probe, i) && result.index == i && result.linear >= previous);
		previous = result.linear;
		assert(previous == level(i, maximum));
		assert(set(Key::LinearProbe, previous) && level(result.index, maximum) == previous);
	}
	assert(previous == maximum && result.index == 1024);
	const unsigned floor = level(1, maximum);
	assert(set(Key::LinearProbe, 0) && result.index == 0);
	assert(set(Key::LinearProbe, 1) && result.index == 1);
	assert(set(Key::LinearProbe, floor / 2) && result.index == 1);
	assert(set(Key::LinearProbe, floor) && level(result.index + 1, maximum) > floor);
	assert(writes == 1 && target.index == 831 && target.linear == raw && target.power == 2);
	assert(!set(Key::Power, 3) && !set(Key::Brightness, 1025) && !set(Key::Linear, maximum + 1));
	assert(!set(Key::Probe, 1025) && !set(Key::LinearProbe, maximum + 1) && writes == 1);
	previous = 0;
	for (unsigned i = 0; i <= maximum; ++i) {
		assert(set(Key::Linear, i) && raw == i && target.linear == i && target.index >= previous);
		previous = target.index;
		if (!i) assert(!previous);
		else assert(previous >= 1);
	}
	assert(previous == 1024);
	// Mode-change dictionary replay (both key orders) must preserve exact low linear brightness.
	assert(set(Key::Linear, 1) && target.index == 1 && target.linear == 1 && raw == 1);
	assert(set(Key::Brightness, target.index) && target.linear == 1 && raw == 1);
	assert(set(Key::Linear, target.linear) && target.linear == 1 && raw == 1);
	assert(set(Key::Linear, target.linear) && set(Key::Brightness, target.index) && target.linear == 1 && raw == 1);
	assert(set(Key::Brightness, 0) && target.index == 0 && target.linear == 0 && raw == 0);
	for (unsigned state : {1u, 0u}) {
		const unsigned dim = state ? level(1, maximum) : 0;
		assert(set(Key::Brightness, 831));
		assert(set(Key::Power, state) && raw == dim && target.index == 831);
		assert(set(Key::Power, 2) && raw == level(831, maximum));
		assert(set(Key::Power, state) && set(Key::Brightness, 700) && raw == dim);
		assert(set(Key::Power, 2) && raw == level(700, maximum) && target.index == 700);
		assert(set(Key::Power, state) && set(Key::Linear, maximum / 2) && raw == dim);
		assert(set(Key::Power, 2) && raw == maximum / 2);
	}
	assert(!target.apply(Key::Power, 0, maximum, result, [](uint32_t) { return false; }));
	assert(target.power == 2 && target.linear == maximum / 2);
	assert(set(Key::Linear, 1) && set(Key::Power, 1) && raw == 1);
}
static void panel() {
	const auto range = xepanel::timing(720000000, 3000, 2000, 1920, 4, 0xffff, 48);
	assert(range.min == 2000 && range.max == 5000 && range.guard == 76);
	assert(range.accepts(3000) && !range.accepts(3001) && !range.accepts(~0u));
	assert(!xepanel::timing(720000000, 0, 2000, 1920, 4, 255, 48).min);
	assert(!xepanel::timing(720000000, 3000, 2000, 1920, 79, 255, 48).min);
	assert(!xepanel::timing(720000000, 3000, 2000, 1920, 4, 63, 48).min);
	assert(!xepanel::timing(600000000, 3000, 2000, 1920, 4, 255, 48).min);
	assert(!xepanel::timing(720000000, 3000, 2000, 1920, 4, 255, 47).min);
	unsigned writesMsa = 0;
	uint8_t sink = 0x90;
	assert(xepanel::clearMsa(0x80, [&](uint8_t &ds, bool write) {
		if (!write) ds = sink;
		else if (++writesMsa == 1) sink |= 1; // acknowledged but not latched
		else sink = ds;
		return true;
	}));
	assert(sink == 0x11 && writesMsa == 2);
	unsigned reads = 0;
	assert(!xepanel::clearMsa(0x80, [&](uint8_t &, bool write) { assert(!write); ++reads; return false; }));
	assert(reads == 3);
	int rollbacks = 0;
	assert(!xepanel::confirm(false, [&] { ++rollbacks; }) && rollbacks == 1);
	assert(xepanel::confirm(true, [&] { ++rollbacks; }) && rollbacks == 1);
	assert((xepanel::red | xepanel::green | xepanel::blue) == 0x3fffffffu);
	assert(xepanel::red == (1023u << 20) && xepanel::green == (1023u << 10) && xepanel::blue == 1023);
	assert(xepanel::format(0x84001400, true) == 0x82001400 && xepanel::format(0x82001400, false) == 0x84001400);
	using namespace intelxebl;
	// EDO142 / DP401-SV3, captured via IODisplayEDID on the MateBook.
	uint8_t edo[] = {
		0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x14,0x8f,0x42,0x01,0x5a,0x51,0x31,0x43,
		0x05,0x24,0x01,0x04,0xb5,0x1e,0x14,0x78,0x03,0x74,0x61,0xaf,0x50,0x3c,0xba,0x23,
		0x0b,0x50,0x54,0x00,0x00,0x00,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,
		0x01,0x01,0x01,0x01,0x01,0x01,0x00,0x00,0x00,0x11,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xfd,0x00,0x30,0x78,0xf6,
		0xf6,0x64,0x01,0x0a,0x20,0x20,0x20,0x20,0x20,0x20,0x00,0x00,0x00,0xfc,0x00,0x45,
		0x44,0x4f,0x31,0x34,0x32,0x0a,0x20,0x20,0x20,0x20,0x20,0x20,0x00,0x00,0x00,0xfe,
		0x00,0x44,0x50,0x34,0x30,0x31,0x2d,0x53,0x56,0x33,0x0a,0x20,0x20,0x20,0x01,0x24,
		0x70,0x20,0x79,0x02,0x00,0x20,0x00,0x0c,0x84,0x8a,0x59,0x8e,0x00,0x00,0x00,0x00,
		0x00,0x00,0x17,0x00,0x21,0x00,0x1d,0xb8,0x0b,0xd0,0x07,0x40,0x0b,0x80,0x07,0x00,
		0xf4,0xca,0x50,0xc4,0x03,0xba,0x34,0x82,0x0b,0x00,0x45,0x54,0x1e,0x5f,0xee,0x5f,
		0x19,0x1c,0x23,0x78,0x26,0x00,0x09,0x07,0x07,0x03,0x00,0x00,0x00,0x50,0x00,0x00,
		0x22,0x00,0x14,0xff,0x2f,0x0c,0x88,0x3f,0x0b,0x71,0x01,0x9b,0x00,0x1f,0x00,0x7f,
		0x07,0x7f,0x00,0x17,0x00,0x05,0x00,0x81,0x00,0x0b,0xe3,0x05,0xf2,0x00,0xe6,0x06,
		0x05,0x01,0x6b,0x66,0x07,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xb1,0x90};
	static_assert(sizeof edo == 256, "EDID length");
	auto m = metadata(edo, 256);
	assert(m.colors == 0xf2 && m.eotf == 5 && m.types == 1 && m.maxCode == 107 && m.avgCode == 102 && m.minCode == 7);
	assert(milliNits(m.full) == 455500 && milliNits(m.peak) == 507500 && milliNits(m.minimum) == 4);
	assert(m.cap(false) == 400 && m.cap(true) == 455 && peakNits(edo, 256) == 508);
	for (unsigned n = 0; n < 256; ++n) assert(!peakNits(edo, n));
	for (unsigned pos : {150u, 217u, 222u}) {
		uint8_t saved = edo[pos]; edo[254] -= 255 - saved; edo[pos] = 255;
		assert(!metadata(edo, 256).eotf);
		edo[pos] = saved; edo[254] += 255 - saved;
	}
	edo[130] = 122; assert(!peakNits(edo, 256));
	assert(level(1, 400) == 2 && level(50, 400) >= 10);
	nativeBrightness(400);
	nativeBrightness(600);
	assert(level(255, 400) == 38);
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
			assert(v >= level(i - 1, max) && v >= 2 && v <= max);
			assert(level(slider(v, max), max) == v);
			if (i >= 128) assert(fabs(v - max * (0.05 + 0.95 * pow(i / 1024., 2.2))) < 1.6);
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

static void recovery() {
	using namespace xepanel;
	assert(resumeAllowed(7, 7, false, false));
	assert(!resumeAllowed(7, 8, false, false)); // old callback blocked through another wake
	assert(!resumeAllowed(8, 8, true, false));
	assert(!resumeAllowed(8, 8, false, true));
	VrrRollback state;
	assert(state.begin(0x10));
	uint8_t sink = 0x90;
	bool writable = false;
	auto aux = [&](uint8_t &ds, bool write) {
		if (!write) ds = sink;
		else if (writable) sink = ds;
		return true; // ACK without a matching readback must fail
	};
	assert(!state.finish(true, clearMsa(0x80, aux)));
	assert(state.pending && !state.begin(sink) && state.boot == 0x10);
	writable = true;
	assert(!state.finish(false, clearMsa(0x80, aux)));
	assert(sink == 0x10 && state.pending && !state.begin(0x90) && state.boot == 0x10);
	assert(state.finish(true, clearMsa(0x80, aux)) && !state.pending);
	assert(state.begin(0xa0) && state.boot == 0xa0);
	assert(state.finish(true, restoreMsaBits(0x80, state.boot, aux)) && sink == 0x90);
}

static void ctm() {
	using namespace xectm;
	assert(encode(0) == 0 && encode(0x80000000) == 0 && encode(1) == 0);
	assert(encode(0x39000000) == 0x3008 && encode(0x38ffffff) == 0);
	assert(encode(0x3e000000) == 0x2800 && encode(0x3e800000) == 0x1800);
	assert(encode(0xbf000000) == 0x8800 && encode(0x3f800000) == 0x7800);
	assert(encode(0x3f803fff) == 0x7800 && encode(0x3f804000) == 0x7808);
	assert(encode(0x40000000) == 0x6800 && encode(0x40800000) == 0x6ff8 && encode(0xff7fffff) == 0xeff8);
	Matrix m = {{0x3f800000,0,0,0, 0,0x3f800000,0,0, 0,0,0x3f800000,0}};
	Request r;
	assert(convert(m, {}, r) && !r.active && r.version == 1);
	assert(r.coeff[0] == 0x78000000 && r.coeff[2] == 0x7800 && r.coeff[5] == 0x78000000);
	m.value[5] = 0x3f600000; m.value[10] = 0x3f400000; // warm 1, .875, .75
	assert(convert(m, {}, r) && r.active && r.coeff[2] == 0xe00 && r.coeff[5] == 0xc000000);
	// Nominal 3250 x 2048 x 120 Hz. Recompute before truncation: scaling
	// the already truncated GOP M by 5/4 loses one count. No live M/N writes.
	constexpr uint64_t clockKHz = 3250ull * 2048 * 120 / 1000;
	constexpr auto dataM = [](uint64_t clock, unsigned bpp) {
		return clock * bpp * 0x800000ull / (810000 * 4 * 8);
	};
	static_assert(clockKHz * 0x80000 / 810000 == 0x7e37a);
	static_assert(dataM(clockKHz, 24) == 0x5ea9c1 && dataM(clockKHz, 30) == 0x765432);
	assert(spatial(0x01000000,0x8a000006,0x21,0) == 0x01000010);
	assert(spatial(0,0x8a100006,0x21,0) == 0 && spatial(0,0x8a000006,0x41,0) == 0);
	assert(spatial(0,0x8a000006,0x21,0x8000) == 0 && spatial(0x1c,0x8a000006,0x21,0) == 0x1c);
}
static void fifoProtection() {
	using namespace intelxeuma;
	static_assert(!hasEmpSdp(true) && hasEmpSdp(false), "MTL 14.00 vs BMG 14.01");
	FifoGuard g{};
	FaultTracker t{};
	for (unsigned i = 0; i < 1000; ++i) {
		assert(!g.capture(t, true, fifo, i, true));
		assert(g.masked && g.pending && !g.sample(t.tripped) && !t.streak);
	}
	assert(g.beginRollback() && !g.beginRollback() && g.blocked);
	assert(!g.capture(t, true, fifo, 1000, false)); // LIVE draining
	assert(g.finishRollback(true, t.tripped));
	assert(!g.masked && g.blocked && g.rollbacks == 1 && g.rearms == 1);
	assert(!g.finishRollback(true, false));
	assert(!g.capture(t, true, fifo, 1001, false));
	assert(g.masked && g.sample(t.tripped));
	assert(!g.capture(t, true, fifo, 1001, false) && t.streak == 1);
	assert(!g.capture(t, true, 0, 1002, false));
	assert(!g.capture(t, true, fifo, 1003, false) && t.streak == 1);
	assert(!g.capture(t, true, fifo, 1004, false));
	assert(g.capture(t, true, fifo, 1005, false));
	assert(t.tripped && g.masked && !g.sample(t.tripped) && !g.beginRollback());
	for (uint32_t hard : {planeFault, atsFault}) {
		g = {}; t = {};
		assert(g.capture(t, true, hard | fifo, 1, true));
		assert(t.hardLatched == hard && !g.beginRollback() && g.masked);
		g = {}; t = {};
		assert(!g.capture(t, true, fifo, 1, true));
		assert(g.capture(t, true, hard, 2, true) && !g.beginRollback());
		g = {}; t = {};
		assert(!g.capture(t, true, fifo, 1, true) && g.beginRollback());
		assert(g.capture(t, true, hard, 2, false));
		assert(!g.finishRollback(true, t.tripped) && g.masked);
	}
	g = {}; t = {};
	assert(!g.capture(t, false, fifo, 1, true) && g.beginRollback());
	assert(!g.finishRollback(false, false) && g.masked && g.blocked && !g.sample(false));
	assert(!g.rollbacks && !g.rearms);
	// A later disable retries MSA restoration without a second beginRollback.
	xepanel::VrrRollback retry{};
	assert(retry.begin(0) && !retry.finish(true, false));
	assert(!g.capture(t, true, fifo, 2, false) && !t.streak);
	assert(retry.finish(true, true) && g.finishRollback(true, t.tripped));
	assert(!g.finishRollback(true, false) && g.rollbacks == 1 && g.rearms == 1);
	assert(g.blocked && !g.masked && (g.fifoIer(0) & fifo));
	assert(!g.capture(t, true, fifo, 3, false) && g.sample(t.tripped) && t.streak == 1);
}

static void fifoInterruptChain() {
	using namespace intelxeuma;
	FifoGuard guard{};
	FaultTracker tracker{};
	constexpr uint32_t vblank = 1u, other = 1u << 8;
	uint32_t ier = vblank | fifo | planeFault, imr = other, iir = 0;
	unsigned interrupts = 0, samples = 0;
	auto raise = [&](uint32_t isr) {
		iir |= isr & ~imr;
		return (iir & ier) != 0;
	};
	for (unsigned frame = 1; frame <= 4; ++frame) {
		if (frame == 2) { // IRQ registration after wake
			ier = guard.fifoIer(ier | fifo | vblank);
			imr = guard.fifoImr(imr | fifo);
		}
		if (raise(fifo)) {
			++interrupts;
			assert(frame == 1 && !guard.capture(tracker, true, iir, frame, false));
			ier = guard.fifoIer(ier);
			imr = guard.fifoImr(imr);
			iir &= ~fifo;
		}
		assert(ier == (vblank | planeFault) && imr == other);
		assert(raise(vblank) && (iir & vblank));
		if (iir & fifo) ++samples;
		guard.capture(tracker, true, iir & faults, frame, false);
		iir &= ~(fifo | vblank);
		assert(tracker.tripped == (frame >= 3));
	}
	assert(interrupts == 1 && samples == 3);
}

static void vrrTakeover() {
	using namespace xepanel;
	assert(!safeScan(31, 1920, 2048, 127) && safeScan(32, 1920, 2048, 127));
	assert(safeScan(1887, 1920, 2048, 127) && !safeScan(1888, 1920, 2048, 127));
	assert(!safeScan(1889, 2000, 2048, 127) && !safeScan(2047, 1920, 2048, 127));
	assert(!safeScan(~0u, 1920, 2048, 127) && !safeScan(100, 1920, 100, 127));
	unsigned tries = 0;
	assert(!waitScan([] { return 0ull; }, [&] { ++tries; return false; }, [] {}));
	assert(tries == 1000);
	uint64_t us = 0;
	assert(!waitScan([&] { return us; }, [] { return false; }, [&] { us += 5000; }));
	assert(us == 20000);
	for (uint32_t offset : {0u, 0x1000u}) {
		const uint32_t regs[] = {0x60434, 0x60424, 0x60438, 0x60a70, 0x60420, 0x60a70};
		const uint32_t vals[] = {2047, 5118, 2047, 0x80000000, 0xa000007f, 0xc0000000};
		unsigned n = 0;
		tries = 0;
		assert(waitScan([] { return 0ull; }, [&] {
			if (++tries < 3) return false;
			armPanel({0x60434 + offset, 0x60424 + offset, 0x60438 + offset, 0x60a70 + offset, 0x60420 + offset},
			    2048, 5119, 0xa000007f, 1u << 31, 1u << 30, [&](uint32_t reg, uint32_t val) {
				assert(n < 6 && reg == regs[n] + offset && val == vals[n]);
				++n;
			});
			return true;
		}, [&] { assert(n == 0); }));
		assert(n == 6 && tries == 3); // SEND is already complete before any LIVE wait
	}
	VrrTrace trace{};
	static_assert(VrrTrace::Count == 7, "six stages with independent IRQ and rollback");
	for (unsigned i = 0; i < VrrTrace::Count; ++i) {
		VrrTrace::Sample s{};
		s.us = i + 1;
		assert(!trace.has(i) && trace.record(i, s) && !trace.record(i, {}));
	}
	assert(!trace.record(VrrTrace::Count, {}) && !trace.record(~0u, {}));
	assert(trace.valid == 0x7f && trace.samples[VrrTrace::FirstIrq].us == 6 && trace.samples[VrrTrace::Rollback].us == 7);
	// In-place takeover of live fixed-RR GOP TG: never writes VRR_CTL or VRR_VSYNC.
	assert(canTakeoverLiveTg(0xa000007f, 0xa000007f, 0x88600000, 1u << 27, 0x80000000, 1u << 31, 2047, 2047, 2047, 2048));
	assert(!canTakeoverLiveTg(0x2000007f, 0xa000007f, 0x88600000, 1u << 27, 0x80000000, 1u << 31, 2047, 2047, 2047, 2048));
	assert(!canTakeoverLiveTg(0xa000007f, 0xa000007f, 0x80600000, 1u << 27, 0x80000000, 1u << 31, 2047, 2047, 2047, 2048));
	assert(!canTakeoverLiveTg(0xa000007f, 0xa000007f, ~0u, 1u << 27, 0x80000000, 1u << 31, 2047, 2047, 2047, 2048));
	assert(!canTakeoverLiveTg(0xa000007f, 0xa000007f, 0x88600000, 1u << 27, 0, 1u << 31, 2047, 2047, 2047, 2048));
	assert(!canTakeoverLiveTg(0xa000007f, 0xa000007f, 0x88600000, 1u << 27, 0x80000000, 1u << 31, 2047, 5118, 2047, 2048));
	{
		const uint32_t regs[] = {0x60434, 0x60424, 0x60438, 0x60a70};
		const uint32_t armVals[] = {2047, 5118, 2047, 0xc0000000};
		const uint32_t disVals[] = {2047, 2047, 2047, 0xc0000000};
		unsigned n = 0;
		armLiveTg({0x60434, 0x60424, 0x60438, 0x60a70, 0x60420}, 2048, 5119, 1u << 31, 1u << 30, [&](uint32_t r, uint32_t v) {
			assert(r != 0x60420 && n < 4 && r == regs[n] && v == armVals[n]);
			++n;
		});
		assert(n == 4);
		n = 0;
		disarmLiveTg({0x60434, 0x60424, 0x60438, 0x60a70, 0x60420}, 2048, 1u << 31, 1u << 30, [&](uint32_t r, uint32_t v) {
			assert(r != 0x60420 && n < 4 && r == regs[n] && v == disVals[n]);
			++n;
		});
		assert(n == 4);
		assert(fixedLiveTg(0xa000007f, 0xa000007f, 2047, 2047, 2047, 2048));
		assert(!fixedLiveTg(0xa000007f, 0xa000007f, 2047, 5118, 2047, 2048));
		assert(!fixedLiveTg(0x2000007f, 0xa000007f, 2047, 2047, 2047, 2048));
	}
}

int main() { vrrTakeover(); fifoInterruptChain(); fifoProtection(); ctm(); recovery(); cursorDdb(); gop(); edidSize(); panel(); puts("MTL display checks passed"); }
