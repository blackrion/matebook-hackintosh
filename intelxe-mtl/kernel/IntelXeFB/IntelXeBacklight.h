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
	const bool toe = slider < 128 && maximum >= 64;
	uint64_t x = (toe ? 128u : slider) << 10, lo = 0, hi = 1 << 20;
	while (lo + 1 < hi) {
		uint64_t m = (lo + hi) / 2, square = m * m >> 20;
		if (((square * square >> 20) * m >> 20) <= x) lo = m;
		else hi = m;
	}
	// Join the existing curve at 1/8 travel, retaining all higher table entries.
	const uint32_t floor = (maximum + 19) / 20;
	const uint32_t value = floor + (uint32_t)((((x * x >> 20) * lo >> 20) * (maximum - floor) + (1 << 19)) >> 20);
	return toe ? 2 + ((slider - 1) * (value - 2) + 63) / 127 : value;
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
inline uint32_t ctaNits(unsigned code) {
	if (!code) return 0;
	uint64_t q = 50u << 16;
	while (code--) q = (q * 66971 + 32768) >> 16;
	return (uint32_t)((q + 32768) >> 16);
}
// DisplayID 2.0 luminance is binary16. Reject negative and non-finite values.
inline uint32_t milliNits(uint16_t bits) {
	unsigned exp = bits >> 10;
	if (exp >= 31) return 0;
	uint64_t m = ((bits & 1023) + (exp ? 1024 : 0)) * 1000ull;
	return (uint32_t)(((m << (exp ? exp : 1)) + (1u << 24)) >> 25);
}
struct Metadata {
	uint16_t full = 0, peak = 0, minimum = 0, colors = 0;
	uint8_t eotf = 0, types = 0, maxCode = 0, avgCode = 0, minCode = 0;
	uint32_t cap(bool optIn) const {
		uint32_t n = milliNits(full) / 1000;
		return optIn && n > 400 && n <= 455 && milliNits(full) <= milliNits(peak) ? n : 400;
	}
	uint32_t ctaMinMilli() const {
		return (uint32_t)((uint64_t)ctaNits(maxCode) * minCode * minCode * 10 / 65025);
	}
	void cta(const uint8_t *p, unsigned len) {
		while (len) {
			unsigned n = *p & 31, tag = *p++ >> 5;
			if (n > --len) return;
			if (tag == 7 && n >= 3) {
				if (p[0] == 5) colors = uint16_t(p[1] | (p[2] << 8));
				if (p[0] == 6) {
					eotf = p[1]; types = p[2]; maxCode = n >= 4 ? p[3] : 0;
					avgCode = n >= 5 ? p[4] : 0; minCode = n >= 6 ? p[5] : 0;
				}
			}
			p += n; len -= n;
		}
	}
};
inline Metadata metadata(const uint8_t *edid, uint32_t size) {
	Metadata m;
	if (!edid) return m;
	for (unsigned block = 1; block < size / 128 && block <= 255; ++block) {
		const uint8_t *e = edid + 128 * block;
		if (e[0] == 2 && e[2] >= 4 && e[2] <= 127) m.cta(e + 4, e[2] - 4);
		if (e[0] != 0x70 || e[1] != 0x20 || e[2] > 121) continue;
		unsigned end = 5 + e[2];
		uint8_t sum = 0;
		for (unsigned j = 1; j <= end; ++j) sum += e[j];
		if (sum) continue;
		for (unsigned i = 5; i + 3 <= end; ) {
			unsigned n = e[i + 2];
			if (n > end - i - 3) break;
			const uint8_t *p = e + i + 3;
			if (e[i] == 0x21 && n == 29) {
				m.full = uint16_t(p[21] | (p[22] << 8)); m.peak = uint16_t(p[23] | (p[24] << 8));
				m.minimum = uint16_t(p[25] | (p[26] << 8));
			} else if (e[i] == 0x81) m.cta(p, n);
			i += 3 + n;
		}
	}
	return m;
}
inline uint32_t peakNits(const uint8_t *edid, uint32_t size) {
	Metadata m = metadata(edid, size);
	return m.peak ? (milliNits(m.peak) + 500) / 1000 : ctaNits(m.maxCode);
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
