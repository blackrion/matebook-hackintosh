// SPDX-License-Identifier: MIT
// MTL DDI A. Only the sleepable display owner may change source, sink or DMC
// policy. A cursor/plane update only requests a full frame (no AUX or waits).
#pragma once

#include "IntelXeDmc.hpp"
#include "IntelXePsr.hpp"
#include "IntelXeUma.h"

namespace xepower {
using xepsr::Reason;

constexpr uint32_t kDc = xedmc::kDcStateEnReg;
constexpr uint32_t kDc5Count = 0x134154u; // MTL DG1_DMC_DEBUG_DC5_COUNT, not a DC6 residency counter
constexpr uint32_t kDcMask = 3u; // 01 up to DC5, 10 up to DC6. 11 is reserved.
constexpr uint32_t kOtherDc = (1u << 30) | (1u << 3); // DC3CO / DC9 have different owners
constexpr uint32_t kManTrk = 0x60910u;
constexpr uint32_t kFullFrame = (1u << 31) | (1u << 13); // MTL partial-enable + continuous full frame
constexpr uint32_t kSingleFrame = 1u << 14; // self-clearing
constexpr uint32_t kPriorLine = 1u << 25;
constexpr uint32_t kDipCtl = 0x60200u, kVsc = 0x60320u;
constexpr uint32_t kVscEnable = 1u << 20, kVscSelect = 3u << 25;
constexpr uint32_t kVscHwData = 2u << 25;
constexpr uint32_t kAlpm = 0x116u;
constexpr uint32_t kPsr = xepsr::DP_PSR_EN_CFG;

struct Request {
	uint8_t psr = 0, dc = 0;
};

inline Request request(bool uma, uint32_t gmd, int pipe, int psr, int dc) {
	Request r{};
	if (!uma || !intelxeuma::display14(gmd) || pipe != 0 || (psr != 1 && psr != 2)) return r;
	r.psr = uint8_t(psr);
	if (psr == 2 && (dc == 5 || dc == 6)) r.dc = uint8_t(dc);
	return r;
}

inline bool edo142(const uint8_t *edid, size_t len) {
	return len >= 128 && edid && edid[8] == 0x14 && edid[9] == 0x8f && edid[10] == 0x42 && edid[11] == 0x01;
}

struct Mode {
	uint32_t width, height, htotal, vblankUs;
	uint64_t clockHz;
	bool internal, edo, dmcLoaded, blocked;
};

struct Sink {
	uint16_t x = 4;
	uint8_t y = 4, latency = 8, rev = 0, rate = 0, lanes = 0;
	bool valid = false;
};

// Read the negotiated link, not MAX_LINK_RATE. A failed capability read can
// never authorize PSR2. Zero granularity bytes have defined eDP defaults.
template<class IO>
inline Sink probe(IO &io, xepsr::Caps &c) {
	Sink s{};
	uint8_t alpm = 0, gran[3] = {}, link[2] = {}, latency = 0;
	c.alpmSupported = c.alpmAuxLessSupported = false;
	if (!c.psr2Supported || !io.readAux(xepsr::DP_RECEIVER_ALPM_CAP, &alpm, 1)) return s;
	c.raw02e = alpm;
	c.alpmSupported = (alpm & xepsr::DP_ALPM_CAP) != 0;
	c.alpmAuxLessSupported = (alpm & xepsr::DP_ALPM_AUX_LESS_CAP) != 0;
	if (!c.alpmSupported || !io.readAux(0x700, &s.rev, 1) || !io.readAux(0x100, link, 2)) return s;
	s.rate = link[0];
	s.lanes = link[1] & 31u;
	if (!s.rate) {
		// eDP can select a supported link-rate table entry instead of BW_SET.
		uint8_t index = 0, entry[2] = {};
		if (!io.readAux(0x115, &index, 1) || index > 7 ||
		    !io.readAux(0x10u + 2u * index, entry, 2)) return s;
		const uint32_t units = entry[0] | (uint32_t(entry[1]) << 8);
		if (units % 1350u) return s; // 200 kbit/s -> multiples of 270 Mbit/s
		s.rate = uint8_t(units / 1350u);
	}
	if (c.suGranularityRequired) {
		if (!io.readAux(0x72, gran, 3)) return s;
		s.x = uint16_t(gran[0] | (uint16_t(gran[1]) << 8));
		if (!s.x) s.x = 4;
		s.y = gran[2] ? gran[2] : 1;
	}
	if (io.readAux(0x2009, &latency, 1)) s.latency = latency & 15u;
	s.valid = true;
	return s;
}

struct Plan {
	uint32_t ctl = 0;
	uint8_t cfg = 0;
	const char *reason = "not-requested";
};

inline Plan psr2Plan(const xepsr::Caps &c, const Sink &s, const Mode &m) {
	Plan p{};
	if (!m.edo || m.width != 2880 || m.height != 1920) { p.reason = "panel"; return p; }
	if (!c.yCoordSupported || !c.yCoordRequired) { p.reason = "needs-gtc"; return p; }
	if (!c.alpmSupported || !s.valid) { p.reason = "alpm-or-aux"; return p; }
	const auto check = xepsr::validatePsr2Params(c, m.width, m.height, m.vblankUs, s.x, s.y);
	if (!check.ready) { p.reason = check.reason; return p; }
	// Use the maximum representable wake budget, 12 lines / three blocks.
	// MTL AUX wake takes 10 us precharge + 8 preamble + 4 PHY + 20 exit.
	if (!m.clockHz || m.htotal <= m.width || m.htotal > 65536u ||
	    m.clockHz > uint64_t(m.htotal) * 12000000u / 42u || s.latency >= 15u) {
		p.reason = "wake-budget"; return p;
	}
	if (s.lanes != 4 || (s.rate != 0x14 && s.rate != 0x1e)) { p.reason = "link"; return p; }
	const uint64_t blankNs = uint64_t(m.htotal - m.width) * 1000000000ull / m.clockHz;
	const uint32_t symbolMHz = s.rate * 27u;
	const bool prior = blankNs <= 100u + (26000u + symbolMHz - 1u) / symbolMHz;
	if (prior && s.rev < 0x05) { p.reason = "short-hblank"; return p; } // eDP 1.4b
	const uint32_t before = s.latency ? s.latency + 1u : 2u;
	const uint32_t idle = before > xepsr::kDefaultIdleFrames ? before : xepsr::kDefaultIdleFrames;
	// No legacy SU_TRACK_ENABLE, no early transport. On Display 14 bit 25
	// means prior-scanline SDP, paired with DPCD 170h bit 4. TP2 = 2500 us.
	p.ctl = xepsr::kPsr2Enable | xepsr::kPsr2BlockCountMask | (prior ? kPriorLine : 0u) |
	        (7u << 13) | (7u << 10) | (2u << 8) | (before << 4) | idle;
	p.cfg = xepsr::DP_PSR_ENABLE_PSR2 | xepsr::DP_PSR_IRQ_HPD_WITH_CRC_ERRORS |
	        (prior ? xepsr::DP_PSR_SU_REGION_SCANLINE_CAP : 0u) | xepsr::DP_PSR_ENABLE;
	p.reason = "ok";
	return p;
}

struct Saved {
	uint32_t ctl, ctl2, imr, debug, trk, dip, vsc[9];
	uint8_t alpm;
	bool valid, alpmTouched, sinkTouched;
};

struct State : xepsr::State {
	Request req{};
	Sink sink{};
	Saved saved{};
	bool cleanup = false, fault = false, dcFault = false;
	uint8_t dc = 0;
	uint32_t dcEnables = 0, dcDisables = 0, dcFailures = 0, fallbacks = 0, sourceErrors = 0;
	const char *dcReason = "off", *psr2Reason = "not-requested";

	bool engaged() const { return active || dc || cleanup || saved.valid; }
};

template<class IO>
inline bool dcOff(IO &io) {
	const uint32_t v = io.read(kDc);
	return v != ~0u && !(v & (kDcMask | kOtherDc));
}

template<class IO>
inline bool busIdle(IO &io) {
	using namespace xepsr;
	return dcOff(io) && !(io.read(EDP_PSR_CTL(0)) & kPsrEnable) &&
	       !(io.read(EDP_PSR2_CTL(0)) & kPsr2Enable) &&
	       isPsr1Idle(io.read(EDP_PSR_STATUS(0))) && isPsr2Idle(io.read(EDP_PSR2_STATUS(0)));
}

// DC6 disable can echo the new value once and then revert. Require seven
// successive matching reads, bounded even when every seventh read glitches.
// Never copy stale unrelated fields over a newer firmware value.
template<class IO>
inline bool setDc(IO &io, uint32_t bits) {
	uint32_t v = io.read(kDc);
	if (v == ~0u || (v & kOtherDc) || bits > 2) return false;
	if ((v & kDcMask) != bits) io.write(kDc, (v & ~kDcMask) | bits);
	unsigned stable = 0;
	for (unsigned n = 0; n < 100; ++n) {
		v = io.read(kDc);
		if (v == ~0u || (v & kOtherDc)) return false;
		if ((v & kDcMask) == bits) {
			if (++stable == 7) return true;
		} else {
			stable = 0;
			io.write(kDc, (v & ~kDcMask) | bits);
			io.delay(1);
		}
	}
	return false;
}

template<class IO>
inline bool sinkWrite(IO &io, uint32_t addr, uint8_t value) {
	uint8_t got = 0;
	return dcOff(io) && io.writeAux(addr, value) && io.readAux(addr, &got, 1) && got == value;
}

template<class IO>
inline bool sourceOff(IO &io, State &s, uint32_t timeout) {
	using namespace xepsr;
	const uint32_t a = io.read(EDP_PSR_CTL(0)), b = io.read(EDP_PSR2_CTL(0));
	if (a == ~0u || b == ~0u) { s.lastReason = Reason::HwInaccessible; return false; }
	if (!s.saved.valid) { // source inherited from firmware on boot / wake
		if ((a | b) & kPsrEnable) s.saved.sinkTouched = true;
		if (b & kPsr2Enable) s.saved.alpmTouched = true;
	}
	if (a & kPsrEnable) io.write(EDP_PSR_CTL(0), a & ~kPsrEnable);
	if (b & kPsr2Enable) io.write(EDP_PSR2_CTL(0), b & ~kPsr2Enable);
	if ((io.read(EDP_PSR_CTL(0)) & kPsrEnable) || (io.read(EDP_PSR2_CTL(0)) & kPsr2Enable)) {
		s.lastReason = Reason::ReadbackFailed; return false;
	}
	if (!waitIdle(0, [&io](uint32_t r) { return io.read(r); }, [&io](uint32_t us) { io.delay(us); },
	              timeout, &s.lastStatus)) {
		++s.exitTimeouts;
		s.lastReason = Reason::DisableTimeout;
		return false;
	}
	return true;
}

template<class IO>
inline bool restore(IO &io, const Saved &v) {
	using namespace xepsr;
	const uint32_t dip = io.read(kDipCtl);
	if (dip == ~0u) return false;
	// Only PSR's VSC slot belongs to us. HDR GMP, DRM and unrelated DIP
	// bits may have changed while self refresh was active.
	const uint32_t base = dip & ~(kVscEnable | kVscSelect);
	io.write(kDipCtl, base);
	for (unsigned n = 0; n < 9; ++n) io.write(kVsc + n * 4, v.vsc[n]);
	const uint32_t target = base | (v.dip & (kVscEnable | kVscSelect));
	io.write(kDipCtl, target);
	io.write(kManTrk, v.trk);
	io.write(EDP_PSR_CTL(0), v.ctl);
	io.write(EDP_PSR2_CTL(0), v.ctl2);
	io.write(EDP_PSR_DEBUG(0), v.debug);
	io.write(EDP_PSR_IIR(0), kPsrIrqAll);
	io.write(EDP_PSR_IMR(0), v.imr);
	return io.read(kDipCtl) == target && io.read(kManTrk) == v.trk &&
	       io.read(EDP_PSR_CTL(0)) == v.ctl && io.read(EDP_PSR2_CTL(0)) == v.ctl2 &&
	       io.read(EDP_PSR_DEBUG(0)) == v.debug && io.read(EDP_PSR_IMR(0)) == v.imr;
}

// The caller must refuse the dependent operation on false. Keep ownership on
// every failure so the next transaction retries cleanup, even after a timeout.
template<class IO>
inline bool quiesce(IO &io, State &s, bool force = false, uint32_t timeout = xepsr::kDefaultWaitTimeoutUs) {
	if (!s.req.psr || (!s.engaged() && !force)) return true;
	s.cleanup = true;
	if (!setDc(io, 0)) {
		++s.dcFailures;
		s.dcFault = true;
		s.dcReason = "off-failed";
		s.lastReason = Reason::DcNotOff;
		return false;
	}
	if (s.dc) ++s.dcDisables;
	s.dc = 0;
	if (!s.dcFault) s.dcReason = "off";
	if (!sourceOff(io, s, timeout)) return false;
	if (s.active) ++s.disables;
	s.active = s.psr2Active = false;
	Saved &v = s.saved;
	if (v.sinkTouched) {
		if (!sinkWrite(io, kPsr, 0)) { ++s.auxFailures; s.lastReason = Reason::AuxFailed; return false; }
		v.sinkTouched = false;
		s.lastDpcd170 = 0;
	}
	if (v.alpmTouched) {
		if (!sinkWrite(io, kAlpm, v.alpm)) { ++s.auxFailures; s.lastReason = Reason::AuxFailed; return false; }
		v.alpmTouched = false;
	}
	if (!io.finishAux()) { ++s.auxFailures; s.lastReason = Reason::AuxFailed; return false; }
	if (v.valid && !restore(io, v)) { s.lastReason = Reason::ReadbackFailed; return false; }
	v = {};
	s.cleanup = false;
	s.lastCtl = 0;
	s.lastReason = Reason::Ok;
	return true;
}

template<class IO>
inline bool enableSource(IO &io, State &s, const xepsr::Caps &c, const Plan &p) {
	using namespace xepsr;
	const bool two = p.ctl != 0;
	auto &v = s.saved;
	v.ctl = io.read(EDP_PSR_CTL(0));
	v.ctl2 = io.read(EDP_PSR2_CTL(0));
	v.trk = io.read(kManTrk);
	v.imr = io.read(EDP_PSR_IMR(0));
	v.debug = io.read(EDP_PSR_DEBUG(0));
	v.dip = io.read(kDipCtl);
	if ((v.ctl & kPsrEnable) || (v.ctl2 & kPsr2Enable) || v.trk == ~0u ||
	    v.debug == ~0u || v.dip == ~0u || !dcOff(io)) {
		s.lastReason = Reason::HwInaccessible;
		return false;
	}
	if (v.dip & kVscEnable) { s.lastReason = Reason::BlockedByOutput; return false; }
	for (unsigned n = 0; n < 9; ++n) v.vsc[n] = io.read(kVsc + n * 4);
	if (two && !io.readAux(kAlpm, &v.alpm, 1)) {
		++s.auxFailures; s.lastReason = Reason::AuxFailed; return false;
	}
	v.valid = true;
	io.write(EDP_PSR_IMR(0), v.imr | kPsrIrqAll);
	io.write(EDP_PSR_IIR(0), kPsrIrqAll);
	// Wa_14013475917: Display 13-14 PSR uses a SW header and HW data
	// with the normal VSC DIP enable clear. Write the entire slot for ECC.
	const uint32_t dip = v.dip & ~(kVscEnable | kVscSelect);
	io.write(kDipCtl, dip);
	const uint32_t header = two ? 0x0e040700u : 0x08020700u;
	io.write(kVsc, header);
	for (unsigned n = 1; n < 9; ++n) io.write(kVsc + n * 4, 0);
	io.write(kDipCtl, dip | kVscHwData);
	if (io.read(kDipCtl) != (dip | kVscHwData) || io.read(kVsc) != header) {
		s.lastReason = Reason::ReadbackFailed; return false;
	}
	// AUX writes can have reached the receiver even on a timeout.
	if (two) {
		v.alpmTouched = true;
		if (!sinkWrite(io, kAlpm, 3u)) { ++s.auxFailures; s.lastReason = Reason::AuxFailed; return false; }
	}
	const uint8_t cfg = two ? p.cfg : dpcdConfigForPsr1(c);
	v.sinkTouched = true;
	if (!sinkWrite(io, kPsr, uint8_t(cfg & ~DP_PSR_ENABLE)) || !sinkWrite(io, kPsr, cfg) ||
	    !io.writeAux(0x600u, 1u) || !io.finishAux()) { // keep the eDP receiver in D0
		++s.auxFailures; s.lastReason = Reason::AuxFailed; return false;
	}
	s.lastDpcd170 = cfg;
	if (io.vrrBusy()) { s.lastReason = Reason::BlockedByVrr; return false; }
	const uint32_t debug = (v.debug & ~kPsrDebugMaskDispRegWrite) | psrDebugMask();
	io.write(EDP_PSR_DEBUG(0), debug);
	if (io.read(EDP_PSR_DEBUG(0)) != debug) { s.lastReason = Reason::ReadbackFailed; return false; }
	if (two) {
		io.write(kManTrk, kFullFrame);
		// Clear TP1/TP3 selection, preserving only the read-only context bit.
		io.write(EDP_PSR_CTL(0), v.ctl & kPsrRestorePsrActiveCtxMask);
		if (io.read(kManTrk) != kFullFrame || io.read(EDP_PSR_CTL(0)) != (v.ctl & kPsrRestorePsrActiveCtxMask)) {
			s.lastReason = Reason::ReadbackFailed; return false;
		}
	}
	const uint32_t ctl = two ? p.ctl : psr1CtlValue(c, kDefaultIdleFrames, true, v.ctl);
	const uint32_t reg = two ? EDP_PSR2_CTL(0) : EDP_PSR_CTL(0);
	io.write(reg, ctl);
	s.lastCtl = io.read(reg);
	s.lastStatus = io.read(two ? EDP_PSR2_STATUS(0) : EDP_PSR_STATUS(0));
	if (s.lastCtl != ctl || s.lastStatus == ~0u) { s.lastReason = Reason::ReadbackFailed; return false; }
	if (io.read(EDP_PSR_IIR(0)) & kPsrIrqError) { s.lastReason = Reason::SourceError; return false; }
	s.active = true;
	s.psr2Active = two;
	s.lastReason = Reason::Ok;
	++s.enables;
	return true;
}

template<class IO>
inline bool arm(IO &io, State &s, const xepsr::Caps &caps, const Mode &m) {
	if (!s.req.psr || s.cleanup || s.fault || m.blocked || !m.internal) return false;
	s.vrrBlocked = io.vrrBusy();
	if (!xepsr::canEnable(caps, true, m.internal, 0, s.vrrBlocked, true, m.vblankUs, &s.lastReason))
		return false;
	if (s.active) return true;
	if (!quiesce(io, s, true)) return false;
	Plan p{};
	if (s.req.psr == 2) {
		p = psr2Plan(caps, s.sink, m);
		s.psr2Reason = p.reason;
		if (!p.ctl) ++s.fallbacks;
	}
	if (!enableSource(io, s, caps, p)) {
		const Reason error = s.lastReason;
		if (!quiesce(io, s, true)) return false;
		s.lastReason = error;
		if (!p.ctl || error == Reason::BlockedByVrr || error == Reason::HwInaccessible ||
		    error == Reason::BlockedByOutput || io.vrrBusy()) return false;
		// Only a confirmed clean rollback can fall back to PSR1.
		s.psr2Reason = xepsr::reasonName(error);
		++s.fallbacks;
		if (!enableSource(io, s, caps, Plan{})) {
			const Reason fallbackError = s.lastReason;
			if (quiesce(io, s, true)) s.lastReason = fallbackError;
			return false;
		}
	}
	if (io.vrrBusy()) {
		if (quiesce(io, s)) s.lastReason = Reason::BlockedByVrr;
		s.vrrBlocked = true;
		return false;
	}
	if (!s.req.dc || s.dcFault) return true;
	if (!s.active || !s.psr2Active) { s.dcReason = "needs-psr2"; return true; }
	if (!m.dmcLoaded) { s.dcReason = "needs-dmc"; return true; }
	if (!setDc(io, s.req.dc == 6 ? 2u : 1u)) {
		s.dcFault = true;
		++s.dcFailures;
		s.dcReason = "enable-failed";
		if (setDc(io, 0)) return true; // keep verified PSR2 with DC off
		s.cleanup = true;
		s.lastReason = Reason::DcNotOff;
		return false;
	}
	++s.dcEnables;
	s.dc = s.req.dc;
	s.dcReason = "allowed";
	return true;
}

template<class IO>
inline bool sync(IO &io, State &s, const xepsr::Caps &caps, const Mode &m) {
	if (!s.req.psr) return true;
	const bool busy = io.vrrBusy();
	if (busy || m.blocked || !m.internal || s.fault || s.cleanup || (s.dc && !m.dmcLoaded)) {
		if (!quiesce(io, s)) return false;
		s.vrrBlocked = busy;
		s.lastReason = busy ? Reason::BlockedByVrr : s.fault ? Reason::SourceError : Reason::BlockedByOutput;
		return true;
	}
	return arm(io, s, caps, m);
}

template<class IO>
inline bool activity(IO &io, unsigned version) {
	if (!version) return false;
	if (version == 2) io.write(kManTrk, kFullFrame | kSingleFrame);
	return xepsr::triggerExit(0, [&io](uint32_t r) { return io.read(r); },
	                         [&io](uint32_t r, uint32_t v) { io.write(r, v); });
}
} // namespace xepower
