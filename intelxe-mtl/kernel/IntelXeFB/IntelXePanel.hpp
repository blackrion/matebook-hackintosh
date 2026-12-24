// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xepanel {
// Stay in active scan, clear of both frame wrap and the earliest decision line.
inline bool safeScan(uint32_t dsl, uint32_t height, uint32_t vmin, uint32_t guard) {
	const uint32_t line = dsl & 0xfffffu;
	return line >= 32 && line + 32 < height && guard < vmin && line + 32 < vmin - guard;
}

template<class Now, class TryCommit, class Pause>
inline bool waitScan(Now now, TryCommit commit, Pause pause) {
	const uint64_t start = now();
	for (unsigned n = 0; n < 1000 && now() - start < 20000; ++n) {
		if (commit()) return true;
		pause();
	}
	return false;
}

// Register addresses come from the selected transcoder. No reads or waits between writes.
struct ArmRegs { uint32_t minReg, maxReg, flipReg, pushReg, ctlReg; };
template<class Write>
inline void armPanel(ArmRegs r, uint32_t minLines, uint32_t maxLines, uint32_t ctl,
                     uint32_t push, uint32_t send, Write write) {
	write(r.minReg, minLines - 1);
	write(r.maxReg, maxLines - 1);
	write(r.flipReg, minLines - 1);
	write(r.pushReg, push);
	write(r.ctlReg, ctl);
	write(r.pushReg, push | send);
}
// When GOP already runs a fixed-RR VRR TG (VMIN == VMAX == FLIPLINE == vt-1, LIVE == 1),
// keep VRR_CTL and VRR_VSYNC untouched and only update timings + SEND_PUSH in-place.
inline bool canTakeoverLiveTg(uint32_t ctl, uint32_t expectedCtl, uint32_t status, uint32_t liveBit,
                              uint32_t push, uint32_t pushEn, uint32_t minReg, uint32_t maxReg,
                              uint32_t flipReg, uint32_t vt) {
	return vt > 0 && ctl == expectedCtl && status != ~0u && (status & liveBit) != 0 &&
	       (push & pushEn) != 0 && minReg == vt - 1 && maxReg == vt - 1 && flipReg == vt - 1;
}
template<class Write>
inline void armLiveTg(ArmRegs r, uint32_t minLines, uint32_t maxLines,
                      uint32_t push, uint32_t send, Write write) {
	write(r.minReg, minLines - 1);
	write(r.maxReg, maxLines - 1);
	write(r.flipReg, minLines - 1);
	write(r.pushReg, push | send);
}
template<class Write>
inline void disarmLiveTg(ArmRegs r, uint32_t fixedLines, uint32_t push, uint32_t send, Write write) {
	write(r.minReg, fixedLines - 1);
	write(r.maxReg, fixedLines - 1);
	write(r.flipReg, fixedLines - 1);
	write(r.pushReg, push | send);
}
inline bool fixedLiveTg(uint32_t ctl, uint32_t expectedCtl, uint32_t minReg,
                        uint32_t maxReg, uint32_t flipReg, uint32_t vt) {
	return vt > 0 && ctl == expectedCtl && minReg == vt - 1 && maxReg == vt - 1 && flipReg == vt - 1;
}

// The fault phase has two independent slots so rollback cannot erase the IRQ evidence.
struct VrrTrace {
	enum Stage { PreOff, PostOff, PreEnable, PostEnable, PostLive, FirstIrq, Rollback, Count };
	struct Sample {
		uint64_t us;
		uint32_t pipe, vtotal, vblank, vsync, vrrVsync, latency, linetime, wm, buf;
		uint32_t ctl, vmin, vmax, flip, push, status, status2, dsl, frame, iir;
	};
	Sample samples[Count];
	uint32_t valid;
	bool has(unsigned i) const { return i < Count && (valid & (1u << i)); }
	bool record(unsigned i, const Sample &s) {
		if (i >= Count || has(i)) return false;
		samples[i] = s;
		valid |= 1u << i;
		return true;
	}
};

struct Timing {
	uint32_t min = 0, max = 0, guard = 0;
	bool accepts(uint32_t ext) const { return min && max > min && ext <= max - min; }
};
inline Timing timing(uint64_t clock, uint32_t ht, uint32_t vt, uint32_t height,
                     uint32_t latency, uint32_t mask, uint32_t floorHz) {
	if (!ht || !vt || vt > 65535 || vt <= height || vt - height <= latency + 1ull ||
	    vt - height - latency > mask || floorHz < 48 || floorHz >= 120) return {};
	const uint64_t pixels = uint64_t(ht) * vt;
	if (clock < pixels * 119 || clock > pixels * 121) return {};
	const uint64_t longest = clock / (uint64_t(ht) * floorHz);
	if (longest <= vt || longest > 0xfffff) return {};
	return {vt, uint32_t(longest), vt - height - latency};
}
inline bool resumeAllowed(unsigned queued, unsigned current, bool suspended, bool stopping) {
	return queued == current && !suspended && !stopping;
}

// Until both devices acknowledge fixed timing, a new snapshot would capture
// the driver's own MSA override as firmware state.
struct VrrRollback {
	uint8_t boot = 0;
	bool pending = false;
	bool begin(uint8_t ds) {
		if (pending) return false;
		boot = ds;
		pending = true;
		return true;
	}
	bool finish(bool fixed, bool msaRestored) {
		pending = !(fixed && msaRestored);
		return !pending;
	}
};

// Preserve unrelated downspread bits even when the sink changes them mid-retry.
template<class Aux> inline bool restoreMsaBits(uint8_t mask, uint8_t original, Aux aux) {
	for (unsigned i = 0; i < 3; ++i) {
		uint8_t ds = 0;
		if (!aux(ds, false)) continue;
		if (!((ds ^ original) & mask)) return true;
		ds = (ds & ~mask) | (original & mask);
		if (aux(ds, true) && aux(ds, false) && !((ds ^ original) & mask)) return true;
	}
	return false;
}
template<class Aux> inline bool clearMsa(uint8_t mask, Aux aux) {
	return restoreMsaBits(mask, 0, aux);
}
template<class Rollback> inline bool confirm(bool live, Rollback rollback) {
	if (!live) rollback();
	return live;
}
constexpr uint32_t red = 0x3ff00000, green = 0xffc00, blue = 0x3ff;
inline uint32_t format(uint32_t ctl, bool ten) {
	return (ctl & ~(31u << 23)) | ((ten ? 2u : 4u) << 24);
}
}
