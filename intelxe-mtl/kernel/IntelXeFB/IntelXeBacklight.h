// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace intelxebl {
// The MateBook's internal eDP link is DDI A. A successful AUX probe alone
// cannot identify an internal display (external DP sinks can answer too).
inline bool internalPanel(bool uma, int auxPort, bool probed) {
	return uma && auxPort == 0 && probed;
}
inline bool publishBacklight(bool internal, bool existing, bool handlerReady) {
	return internal && !existing && handlerReady;
}
constexpr uint32_t panelTFT = 2;
inline bool appleSense(bool internal, int index, uint32_t *type, uint32_t *primary,
                       uint32_t *extended, uint32_t *display) {
	if (!internal || index != 0) return false;
	// No legacy three-pin sense codes on eDP. Tahoe requests only display.
	if (type) *type = 0;
	if (primary) *primary = 0;
	if (extended) *extended = 0;
	if (display) *display = panelTFT;
	return true;
}

// x^2.2 = x*x*fifth_root(x), Q20. No floating point in the kernel.
inline uint32_t level(uint32_t slider, uint32_t maximum) {
	if (!slider) return 0;
	if (slider >= 1024) return maximum;
	uint64_t x = slider << 10, lo = 0, hi = 1 << 20;
	while (lo + 1 < hi) {
		uint64_t m = (lo + hi) / 2, square = m * m >> 20;
		if (((square * square >> 20) * m >> 20) <= x) lo = m;
		else hi = m;
	}
	const uint32_t floor = (maximum + 19) / 20;
	return floor + (uint32_t)((((x * x >> 20) * lo >> 20) * (maximum - floor) + (1 << 19)) >> 20);
}
inline uint32_t slider(uint32_t raw, uint32_t maximum) {
	if (!raw) return 0;
	if (raw >= maximum) return 1024;
	uint32_t l = 1, h = 1024;
	while (l < h) {
		uint32_t m = (l + h) / 2;
		if (level(m, maximum) < raw) l = m + 1;
		else h = m;
	}
	return l;
}

// AppleBacklightExpert getIndexForRawBacklightValue: last entry <= raw,
// then move up only if the next entry is strictly nearer. Never map a lit
// linear value (raw > 0) to index 0 (off). Leave PNLF's slider() unchanged.
inline uint32_t nativeIndex(uint32_t raw, uint32_t maximum) {
	if (!raw) return 0;
	if (raw >= maximum) return 1024;
	if (raw < level(1, maximum)) return 1;
	uint32_t lo = 1, hi = 1024;
	while (lo + 1 < hi) {
		const uint32_t mid = (lo + hi) / 2;
		if (level(mid, maximum) <= raw) lo = mid;
		else hi = mid;
	}
	return level(hi, maximum) - raw < raw - level(lo, maximum) ? hi : lo;
}

// AppleBacklightExpert publishes table indices and raw table endpoints.
// Preserve the requested coordinate when many indices share one raw value.
enum class Key { Brightness, Linear, Power, Probe, LinearProbe, Snapshot };
struct Target {
	uint32_t index = 0, linear = 0, power = 2;
	uint32_t output(uint32_t maximum) const {
		// Dim to the lowest lit entry, never raise a low linear request.
		const uint32_t dim = level(1, maximum);
		return !power ? 0 : power == 1 && linear > dim ? dim : linear;
	}
	template<class Write> bool apply(Key key, uint32_t value, uint32_t maximum, Target &result, Write write) {
		if (!maximum) return false;
		result = *this;
		switch (key) {
		case Key::Snapshot: return true;
		case Key::Power:
			if (value > 2) return false;
			result.power = value;
			break;
		case Key::Brightness:
			if (value > 1024) return false;
			// Replaying the already-committed brightness index (e.g., IODisplay
			// doUpdate) must keep an exact linear target instead of rounding it.
			if (value != result.index) {
				result.index = value;
				result.linear = level(value, maximum);
			}
			break;
		case Key::Probe:
			if (value > 1024) return false;
			result.index = value;
			result.linear = level(value, maximum);
			break;
		case Key::Linear: case Key::LinearProbe:
			if (value > maximum) return false;
			result.linear = value;
			result.index = nativeIndex(value, maximum);
			break;
		}
		if (key == Key::Probe || key == Key::LinearProbe) return true;
		if (!write(result.output(maximum))) return false;
		*this = result;
		return true;
	}
};

// CTA-861 HDR Static Metadata block. Desired content peak = 50 * 2^(code/32).
inline uint32_t peakNits(const uint8_t *edid, uint32_t size) {
	for (uint32_t off = 128; off + 128 <= size; off += 128) {
		const uint8_t *e = edid + off;
		if (e[0] != 2 || e[2] > 127) continue;
		for (unsigned i = 4; i < e[2]; ) {
			unsigned n = e[i] & 31;
			if (i + n >= e[2]) break;
			if ((e[i] >> 5) == 7 && n >= 4 && e[i + 1] == 6 && e[i + 4]) {
				uint64_t q = 50u << 16;
				for (unsigned k = 0; k < e[i + 4]; ++k) q = (q * 66971 + 32768) >> 16;
				return (uint32_t)((q + 32768) >> 16);
			}
			i += n + 1;
		}
	}
	return 0;
}

// intel_dp_aux_backlight.c and drm_dp.h. Mode is a read-modify-write,
// distinct from VESA display control (0x720). Leave panel power to firmware.
struct Panel {
	uint32_t maximum = 0, raw = 0;
	bool active = false;
	bool intel = false, wide = false;
	template<class Aux> bool probe(Aux aux, uint32_t nits = 0) {
		*this = {};
		uint8_t cap[4] = {}, b[2] = {}, mode;
		if (aux(0x340, cap, 4, false) && cap[0] && cap[0] != 255 && (cap[1] & 16) && (cap[2] & 1) &&
		    aux(0x344, &mode, 1, false) && aux(0x354, b, 2, false)) {
			intel = true;
			raw = b[0] + 256u * b[1];
			maximum = nits ? nits : 400;
			active = (mode & 16) != 0 && raw != 0;
			if (!active) raw = maximum;
			else if (raw > maximum) maximum = raw;
			return true;
		}
		if (!aux(0x700, cap, 3, false) || cap[0] > 5 || !(cap[1] & 1) || !(cap[2] & 2) ||
		    !aux(0x721, &mode, 1, false)) return false;
		wide = cap[2] & 4;
		uint8_t bits = 0;
		if (wide) {
			if (!aux(0x724, &bits, 1, false)) return false;
			bits &= 31;
			if (!bits || bits > 16) return false;
		}
		if (!aux(0x722, b, wide ? 2 : 1, false)) return false;
		raw = wide ? b[0] * 256u + b[1] : b[0];
		maximum = wide ? (1u << bits) - 1 : 255;
		active = (mode & 3) == 2 && raw != 0;
		if (!active) raw = maximum;
		else if (raw > maximum) { maximum = 0; active = false; return false; }
		return true;
	}
	template<class Aux> bool readLevel(Aux aux, uint32_t &value) const {
		uint8_t b[2] = {};
		if (!maximum || !aux(intel ? 0x354 : 0x722, b, intel || wide ? 2 : 1, false)) return false;
		value = intel ? b[0] + 256u * b[1] : wide ? b[0] * 256u + b[1] : b[0];
		return true;
	}
	template<class Aux> bool write(Aux aux, uint32_t value) {
		if (!maximum || value > maximum) return false;
		uint8_t mode, low = (uint8_t)value, high = (uint8_t)(value >> 8);
		uint32_t reg = intel ? 0x344 : 0x721;
		if (!aux(reg, &mode, 1, false)) return false;
		uint8_t next = intel ? mode | 16 : (mode & ~3) | 2;
		uint8_t data[4] = {intel || !wide ? low : high, intel ? high : low, 0, 0};
		if (!aux(intel ? 0x354 : 0x722, data, intel ? 4 : wide ? 2 : 1, true)) return false;
		if (next != mode && !aux(reg, &next, 1, true)) return false;
		active = true;
		return true;
	}
};
}
