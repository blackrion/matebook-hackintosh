// SPDX-License-Identifier: MIT
// Intel Display 14.00 (Meteor Lake) native 10-bpc eDP link reconfiguration policy,
// exact DATA_M 30/24 scaling, BSpec transcoder reprogram sequence, and atomic
// GOP 8-bpc rollback state machine.
//
// Pure freestanding C++17 (<stdint.h> only, zero FPU, zero allocation) so the exact
// same code compiles into IntelXeFB.kext and host ASan/UBSan unit tests.
#pragma once
#include <stdint.h>

namespace xebpc10 {

// Display 14.00 Pipe A / Transcoder A MMIO offsets (strictly Pipe A / DDI A eDP)
constexpr uint32_t kRegTransconf      = 0x70008u;
constexpr uint32_t kRegTransDdiFunc   = 0x60400u;
constexpr uint32_t kRegTransMsaMisc   = 0x60410u;
constexpr uint32_t kRegTransVrrCtl    = 0x60420u;
constexpr uint32_t kRegTransVrrVmax   = 0x60424u;
constexpr uint32_t kRegTransVrrStatus = 0x6042Cu;
constexpr uint32_t kRegTransVrrVmin   = 0x60434u;
constexpr uint32_t kRegTransVrrFlipline = 0x60438u;
constexpr uint32_t kRegTransPush      = 0x60A70u;
constexpr uint32_t kRegPipeMisc       = 0x70030u;
constexpr uint32_t kRegTransDataM1    = 0x60030u;
constexpr uint32_t kRegTransDataN1    = 0x60034u;
constexpr uint32_t kRegPlaneCtl1      = 0x70180u;
constexpr uint32_t kRegPlaneSurf1     = 0x7019Cu;
constexpr uint32_t kRegCurCntr        = 0x70080u;
constexpr uint32_t kRegCurBase        = 0x70084u;
constexpr uint32_t kRegCurPos         = 0x70088u;
constexpr uint32_t kRegFrmCount       = 0x70040u;
constexpr uint32_t kRegDePipeIir      = 0x44408u;

// Bitfields
constexpr uint32_t kEnable            = 1u << 31;
constexpr uint32_t kTransconfState    = 1u << 30;
constexpr uint32_t kVrrStatusEnLive   = 1u << 27; // TRANS_VRR_STATUS VRR_EN_LIVE (Display 14.00)
constexpr uint32_t kTransPushEn       = 1u << 31;
constexpr uint32_t kTransPushSend     = 1u << 30;
constexpr uint32_t kVrrOffTimeoutUs   = 250000u;  // 250 ms for VRR_STATUS_VRR_EN_LIVE clear
constexpr uint32_t kVrrOnTimeoutUs    = 100000u;  // 100 ms for VRR_STATUS_VRR_EN_LIVE assert
constexpr uint32_t kPipeFifoUnderrun  = 1u << 31;
constexpr uint32_t kCurModeMask       = 0x27u;

// TRANS_DDI_FUNC_CTL
constexpr uint32_t kFuncPortMask      = 0xFu << 27;
constexpr uint32_t kFuncPortDdiA      = 1u << 27;
constexpr uint32_t kFuncModeMask      = 7u << 24;
constexpr uint32_t kFuncModeDpSst     = 2u << 24;
constexpr uint32_t kFuncBpcMask       = 7u << 20;
constexpr uint32_t kFuncBpc8          = 0u << 20;
constexpr uint32_t kFuncBpc10         = 1u << 20;
constexpr uint32_t kFuncWidthMask     = 7u << 1;

// TRANS_MSA_MISC (DP 1.4 Table 2-96)
constexpr uint32_t kMsaBpcMask        = 7u << 5;
constexpr uint32_t kMsaBpc8           = 1u << 5; // 0x20
constexpr uint32_t kMsaBpc10          = 2u << 5; // 0x40
constexpr uint32_t kMsaRgbCheckMask   = 0xEEu;   // BPC bits 7:5 + color format bits 3:1

// PIPE_MISC
constexpr uint32_t kPipeMiscBpcMask   = 7u << 5; // 0xE0
constexpr uint32_t kPipeMiscBpc8      = 0u << 5; // 0x00
constexpr uint32_t kPipeMiscBpc10     = 1u << 5; // 0x20
constexpr uint32_t kPipeMiscDitherEn  = 1u << 4; // 0x10
constexpr uint32_t kPipeMiscDitherTyp = 3u << 2; // 0x0C (0 = spatial)
constexpr uint32_t kPipeMiscColorMask = 0xFCu;   // BPC[7:5] | DITHER_EN[4] | DITHER_TYPE[3:2]

// TRANS_DATA_M1 / N1
constexpr uint32_t kDataMNMask        = 0x00FFFFFFu;
constexpr uint32_t kTuSizeShift       = 25u;
constexpr uint32_t kTuSizeMask        = 0x3Fu << kTuSizeShift;
constexpr uint32_t kMaxLinkUtilPct    = 98u;   // require >= 2% link headroom (EDO142 10-bpc = 92.44%)
constexpr uint32_t kSettleFrames      = 600u;  // ~5 s at 120 Hz without underrun -> settled

enum class Reason : uint8_t {
	BootDisabled = 0,
	RollbackLocked,
	NotUma,
	NotInternal,
	NotPipeA,
	NotLive,
	DscActive,
	VrrActive,
	PsrActive,
	FbcActive,
	DcStatesOn,
	ExtraPlanesOn,
	PanelBelow10Bpc,
	NotEdpSst,
	InvalidLanes,
	Not8Bpc,
	MsaMismatch,
	InvalidDataMN,
	LinkBwExceeded,
	Already10Bpc,
	Ok,
	PlaneOffTimeout,
	VrrOffTimeout,
	TransOffTimeout,
	TransOnTimeout,
	VerifyTransOff,
	VerifyRegMismatch,
	VerifyFrameStall,
	VerifyUnderrun,
	VerifyDpcdLost,
	RuntimeUnderrun,
};

inline const char *reasonName(Reason r) {
	switch (r) {
	case Reason::BootDisabled:      return "boot-disabled";
	case Reason::RollbackLocked:    return "rollback-locked";
	case Reason::NotUma:            return "not-uma";
	case Reason::NotInternal:       return "not-internal";
	case Reason::NotPipeA:          return "not-pipe-a";
	case Reason::NotLive:           return "not-live";
	case Reason::DscActive:         return "dsc-active";
	case Reason::VrrActive:         return "vrr-active";
	case Reason::PsrActive:         return "psr-active";
	case Reason::FbcActive:         return "fbc-active";
	case Reason::DcStatesOn:        return "dc-states-on";
	case Reason::ExtraPlanesOn:     return "extra-planes-on";
	case Reason::PanelBelow10Bpc:   return "panel-below-10bpc";
	case Reason::NotEdpSst:         return "not-edp-sst";
	case Reason::InvalidLanes:      return "invalid-lanes";
	case Reason::Not8Bpc:           return "not-8bpc";
	case Reason::MsaMismatch:       return "msa-mismatch";
	case Reason::InvalidDataMN:     return "invalid-data-mn";
	case Reason::LinkBwExceeded:    return "link-bw-exceeded";
	case Reason::Already10Bpc:      return "already-10bpc";
	case Reason::Ok:                return "ok";
	case Reason::PlaneOffTimeout:   return "plane-off-timeout";
	case Reason::VrrOffTimeout:     return "vrr-off-timeout";
	case Reason::TransOffTimeout:   return "trans-off-timeout";
	case Reason::TransOnTimeout:    return "trans-on-timeout";
	case Reason::VerifyTransOff:    return "verify-trans-off";
	case Reason::VerifyRegMismatch: return "verify-reg-mismatch";
	case Reason::VerifyFrameStall:  return "verify-frame-stall";
	case Reason::VerifyUnderrun:    return "verify-underrun";
	case Reason::VerifyDpcdLost:    return "verify-dpcd-lost";
	case Reason::RuntimeUnderrun:   return "runtime-underrun";
	}
	return "unknown";
}

// Parse EDID 1.4+ digital color bit depth (base block byte 20, bits 6:4).
// Returns 6, 8, 10, 12, 14, or 16; returns 0 if < EDID 1.4, analog, undefined, or reserved.
inline uint32_t edidBpc(const uint8_t *edid, uint32_t len) {
	if (!edid || len < 128u) return 0u;
	if (edid[18] != 1u || edid[19] < 4u) return 0u;
	if ((edid[20] & 0x80u) == 0u) return 0u;
	const uint32_t code = (edid[20] >> 4) & 7u;
	if (code < 1u || code > 6u) return 0u;
	return 4u + code * 2u;
}

// Verify DPCD 0x202..0x204 (LANE0_1_STATUS, LANE2_3_STATUS, LANE_ALIGN_STATUS_UPDATED):
// every active lane has CR (bit 0) + EQ (bit 1) + Symbol Lock (bit 2), and interlane align (0x204 bit 0) is set.
inline bool dpcdLinkOk(const uint8_t st[3], uint32_t lanes) {
	if (!st || (lanes != 1u && lanes != 2u && lanes != 4u)) return false;
	if ((st[2] & 0x01u) == 0u) return false;
	for (uint32_t l = 0; l < lanes; ++l) {
		const uint8_t nibble = (uint8_t)((st[l >> 1] >> ((l & 1u) * 4u)) & 0x0Fu);
		if ((nibble & 0x07u) != 0x07u) return false;
	}
	return true;
}

// Decode DisplayPort lane count from TRANS_DDI_FUNC_CTL bits 3:1 (1, 2, or 4 lanes; 0 if invalid).
inline uint32_t ddiLanes(uint32_t ddiFuncCtl) {
	const uint32_t w = (ddiFuncCtl & kFuncWidthMask) >> 1;
	if (w == 0u) return 1u;
	if (w == 1u) return 2u;
	if (w == 3u) return 4u;
	return 0u;
}

// Scale TRANS_DATA_M1 from 8-bpc (24 bpp) to 10-bpc (30 bpp) on the same link rate/lanes/LINK_M/N:
//   M_10 = round(M_8 * 30 / 24) = (M_8 * 5 + 2) / 4
// Validates TU in [32, 64], 0 < M_8 < N, M_10 <= 0xFFFFFF, M_10 < N, and M_10 / N <= maxPercent%.
inline bool scaleDataM8To10(uint32_t dataMReg8, uint32_t dataNReg, uint32_t maxPercent, uint32_t &outDataMReg10) {
	const uint32_t tu = ((dataMReg8 & kTuSizeMask) >> kTuSizeShift) + 1u;
	const uint32_t m8 = dataMReg8 & kDataMNMask;
	const uint32_t n  = dataNReg & kDataMNMask;
	if (tu < 32u || tu > 64u || !m8 || !n || m8 >= n || maxPercent == 0u || maxPercent > 100u) return false;
	const uint64_t m10 = ((uint64_t)m8 * 5ull + 2ull) / 4ull;
	if (m10 > kDataMNMask || m10 >= n) return false;
	if (m10 * 100ull > (uint64_t)n * (uint64_t)maxPercent) return false;
	outDataMReg10 = (dataMReg8 & ~kDataMNMask) | (uint32_t)m10;
	return true;
}

// Compute PIPE_MISC for 8-bpc rollback target: BPC_8 with spatial dither ONLY when scanning out
// a wide plane (10-bit/FP16); dither=0 when scanning out an 8-bit plane.
inline uint32_t pipeMiscFor8Bpc(uint32_t misc, bool planeWide) {
	const uint32_t base = misc & ~kPipeMiscColorMask;
	return planeWide ? (base | kPipeMiscBpc8 | kPipeMiscDitherEn) : (base | kPipeMiscBpc8);
}

inline uint32_t pipeMiscFor10Bpc(uint32_t misc) {
	return (misc & ~kPipeMiscColorMask) | kPipeMiscBpc10;
}

// Identify Display 14.00 GOP Fixed-RR VRR Timing Generator (TRANS_VRR_CTL[31] == 1 with
// VMIN == VMAX == FLIPLINE == fVT - 1 and no dead MMIO sentinel 0xFFFFFFFF).
inline bool isFixedRrVrrTg(uint32_t vrrCtl, uint32_t vrrVmin, uint32_t vrrVmax,
                           uint32_t vrrFlipline, uint32_t transPush, uint32_t expectedVt) {
	if (vrrCtl == 0xFFFFFFFFu || vrrVmin == 0xFFFFFFFFu || vrrVmax == 0xFFFFFFFFu ||
	    vrrFlipline == 0xFFFFFFFFu || transPush == 0xFFFFFFFFu) {
		return false;
	}
	if ((vrrCtl & kEnable) == 0u) return false;
	if (vrrVmin != vrrVmax || vrrVmax != vrrFlipline) return false;
	if (expectedVt != 0u && vrrVmin != expectedVt - 1u) return false;
	return true;
}

struct AdmissionInput {
	bool optIn = false;
	bool isUma = false;
	bool isInternal = false;
	int  pipe = -1;
	bool live = false;
	bool dscActive = false;
	bool vrrActive = false;
	bool psrActive = false;
	bool fbcActive = false;
	bool dcStatesOn = false;
	bool extraPlanesOn = false;
	bool rolledBack = false;
	uint32_t edidBpc = 0;
	uint32_t transconf = 0;
	uint32_t ddiFuncCtl = 0;
	uint32_t msaMisc = 0;
	uint32_t pipeMisc = 0;
	uint32_t dataM = 0;
	uint32_t dataN = 0;
	uint32_t dpcdMaxLanes = 0; // optional DPCD 0x002 & 0x1F (0 = unknown/skip upper-bound check)
	uint32_t vrrCtl = 0;       // TRANS_VRR_CTL(0)
	uint32_t vrrVmin = 0;      // TRANS_VRR_VMIN(0)
	uint32_t vrrVmax = 0;      // TRANS_VRR_VMAX(0)
	uint32_t vrrFlipline = 0;  // TRANS_VRR_FLIPLINE(0)
	uint32_t transPush = 0;    // TRANS_PUSH(0)
	uint32_t expectedVt = 0;   // expected fVT (0 = skip exact VT check)
};

struct SavedRegs {
	uint32_t transconf = 0;
	uint32_t ddiFuncCtl = 0;
	uint32_t msaMisc = 0;
	uint32_t pipeMisc = 0;
	uint32_t dataM = 0;
	uint32_t dataN = 0;
	uint32_t vrrCtl = 0;
	uint32_t vrrVmin = 0;
	uint32_t vrrVmax = 0;
	uint32_t vrrFlipline = 0;
	uint32_t transPush = 0;
	bool     vrrWasOn = false;
	bool     valid = false;
};

struct Plan {
	Reason   reason = Reason::BootDisabled;
	uint32_t lanes = 0;
	uint32_t targetDdiFuncCtl = 0;
	uint32_t targetMsaMisc = 0;
	uint32_t targetPipeMisc = 0;
	uint32_t targetDataM = 0;
	uint32_t targetDataN = 0;
	SavedRegs saved = {};
};

inline bool evaluateAdmission(const AdmissionInput &in, Plan &out) {
	out = {};
	if (!in.optIn)          { out.reason = Reason::BootDisabled;    return false; }
	if (in.rolledBack)      { out.reason = Reason::RollbackLocked;  return false; }
	if (!in.isUma)          { out.reason = Reason::NotUma;          return false; }
	if (!in.isInternal)     { out.reason = Reason::NotInternal;     return false; }
	if (in.pipe != 0)       { out.reason = Reason::NotPipeA;        return false; }
	if (!in.live || !(in.transconf & kEnable)) { out.reason = Reason::NotLive; return false; }
	if (in.dscActive)       { out.reason = Reason::DscActive;       return false; }
	const bool vrrCtlEnabled = (in.vrrCtl & kEnable) != 0u;
	const bool fixedVrrTg = vrrCtlEnabled &&
	    isFixedRrVrrTg(in.vrrCtl, in.vrrVmin, in.vrrVmax, in.vrrFlipline, in.transPush, in.expectedVt);
	if (in.vrrActive || (vrrCtlEnabled && !fixedVrrTg)) {
		out.reason = Reason::VrrActive;
		return false;
	}
	if (in.psrActive)       { out.reason = Reason::PsrActive;       return false; }
	if (in.fbcActive)       { out.reason = Reason::FbcActive;       return false; }
	if (in.dcStatesOn)      { out.reason = Reason::DcStatesOn;      return false; }
	if (in.extraPlanesOn)   { out.reason = Reason::ExtraPlanesOn;   return false; }
	if (in.edidBpc < 10u)   { out.reason = Reason::PanelBelow10Bpc; return false; }

	if ((in.ddiFuncCtl & (kEnable | kFuncPortMask | kFuncModeMask)) !=
	    (kEnable | kFuncPortDdiA | kFuncModeDpSst)) {
		out.reason = Reason::NotEdpSst;
		return false;
	}
	const uint32_t lanes = ddiLanes(in.ddiFuncCtl);
	if (!lanes || (in.dpcdMaxLanes && lanes > in.dpcdMaxLanes)) {
		out.reason = Reason::InvalidLanes;
		return false;
	}
	out.lanes = lanes;

	const uint32_t curBpc = in.ddiFuncCtl & kFuncBpcMask;
	if (curBpc == kFuncBpc10 && (in.msaMisc & kMsaRgbCheckMask) == kMsaBpc10) {
		out.reason = Reason::Already10Bpc;
		out.targetDdiFuncCtl = in.ddiFuncCtl;
		out.targetMsaMisc    = in.msaMisc;
		out.targetPipeMisc   = pipeMiscFor10Bpc(in.pipeMisc);
		out.targetDataM      = in.dataM;
		out.targetDataN      = in.dataN;
		return true;
	}
	if (curBpc != kFuncBpc8) {
		out.reason = Reason::Not8Bpc;
		return false;
	}
	if ((in.msaMisc & kMsaRgbCheckMask) != kMsaBpc8) {
		out.reason = Reason::MsaMismatch;
		return false;
	}

	const uint32_t tu = ((in.dataM & kTuSizeMask) >> kTuSizeShift) + 1u;
	const uint32_t m8 = in.dataM & kDataMNMask;
	const uint32_t n  = in.dataN & kDataMNMask;
	if (tu < 32u || tu > 64u || !m8 || !n || m8 >= n) {
		out.reason = Reason::InvalidDataMN;
		return false;
	}
	uint32_t targetDataM = 0;
	if (!scaleDataM8To10(in.dataM, in.dataN, kMaxLinkUtilPct, targetDataM)) {
		out.reason = Reason::LinkBwExceeded;
		return false;
	}

	out.reason           = Reason::Ok;
	out.targetDdiFuncCtl = (in.ddiFuncCtl & ~kFuncBpcMask) | kFuncBpc10;
	out.targetMsaMisc    = (in.msaMisc & ~kMsaBpcMask) | kMsaBpc10;
	out.targetPipeMisc   = pipeMiscFor10Bpc(in.pipeMisc);
	out.targetDataM      = targetDataM;
	out.targetDataN      = in.dataN;
	out.saved            = {in.transconf, in.ddiFuncCtl, in.msaMisc, in.pipeMisc, in.dataM, in.dataN,
	                        in.vrrCtl, in.vrrVmin, in.vrrVmax, in.vrrFlipline, in.transPush, fixedVrrTg, true};
	return true;
}

struct State {
	bool      optIn = false;
	bool      active = false;
	bool      rolledBack = false;
	bool      settled = false;
	uint32_t  rollbacks = 0;
	uint32_t  attempts = 0;
	uint32_t  edidBpc = 0;
	uint32_t  lanes = 0;
	uint32_t  activeSinceFrame = 0;
	Reason    reason = Reason::BootDisabled;
	SavedRegs saved = {};

	// Monitor post-switch runtime frames; returns true if a FIFO underrun requires immediate rollback.
	bool observeRuntime(uint32_t curFrame, bool fifoUnderrun) {
		if (!active || settled) return false;
		if (fifoUnderrun) return true;
		if ((uint32_t)(curFrame - activeSinceFrame) >= kSettleFrames) settled = true;
		return false;
	}

	// System S0ix/D3cold suspend drops display hardware state; clear active/settled so wake
	// (including blanked wake followed by unblank) always re-verifies or re-applies 10-bpc,
	// while preserving rolledBack lockout and rollback counters.
	void onSuspend() {
		active = false;
		settled = false;
	}

	// True when unblank/DPMS-on should invoke applyBpc10(): either not active yet (e.g. post-suspend
	// blanked wake) or hardware TRANS_DDI_FUNC_CTL was reset away from 10-bpc. Never bypasses rolledBack.
	bool needsUnblankReapply(uint32_t ddiFuncCtl) const {
		if (!optIn || rolledBack) return false;
		return !active || (ddiFuncCtl & kFuncBpcMask) != kFuncBpc10;
	}
};

struct PlaneSnapshot {
	uint32_t planeCtl = 0;
	uint32_t planeSurf = 0;
	uint32_t curCntr = 0;
	uint32_t curPos = 0;
	uint32_t curBase = 0;
	bool     planeWasOn = false;
	bool     curWasOn = false;
};

template<class Rd>
inline PlaneSnapshot capturePlanes(Rd rd) {
	PlaneSnapshot ps = {};
	ps.planeCtl  = rd(kRegPlaneCtl1);
	ps.planeSurf = rd(kRegPlaneSurf1);
	ps.curCntr   = rd(kRegCurCntr);
	ps.curPos    = rd(kRegCurPos);
	ps.curBase   = rd(kRegCurBase);
	ps.planeWasOn = (ps.planeCtl != 0xFFFFFFFFu) && ((ps.planeCtl & kEnable) != 0u);
	ps.curWasOn   = (ps.curCntr != 0xFFFFFFFFu) && ((ps.curCntr & kCurModeMask) != 0u);
	return ps;
}

// Display 14.00 intel_vrr_tg_enable sequence after TRANSCONF is live (matches xepanel::armPanel):
// program fixed VMIN/VMAX/FLIPLINE -> TRANS_PUSH (EN) -> TRANS_VRR_CTL (ENABLE) -> TRANS_PUSH (EN|SEND)
// -> wait for VRR_STATUS_VRR_EN_LIVE (bit 27). Used to atomically restore GOP Fixed-RR VRR TG on rollback.
template<class Rd, class Wr, class WaitBits>
inline void restoreFixedVrrTg(const SavedRegs &saved, Rd rd, Wr wr, WaitBits waitBits) {
	if (!saved.vrrWasOn) return;
	wr(kRegTransVrrVmin, saved.vrrVmin);
	wr(kRegTransVrrVmax, saved.vrrVmax);
	wr(kRegTransVrrFlipline, saved.vrrFlipline);
	const uint32_t pushEn = (saved.transPush & ~kTransPushSend) | kTransPushEn;
	wr(kRegTransPush, pushEn);
	wr(kRegTransVrrCtl, saved.vrrCtl);
	(void)rd(kRegTransVrrCtl);
	wr(kRegTransPush, pushEn | kTransPushSend);
	(void)rd(kRegTransPush);
	(void)waitBits(kRegTransVrrStatus, kVrrStatusEnLive, kVrrStatusEnLive, kVrrOnTimeoutUs);
}

// Atomically restore the saved GOP 8-bpc register set using the safe Display 14.00 transcoder sequence
// (keeping DDI_BUF_CTL / PORT_BUF_CTL1 / PHY / PLL / eDP backlight powered and trained).
template<class Rd, class Wr, class WaitBits, class WaitVblank>
inline bool rollbackBpc10WithPlanes(State &state, Reason why, bool planeWide, const PlaneSnapshot &ps,
                                    Rd rd, Wr wr, WaitBits waitBits, WaitVblank waitVblank) {
	if (!state.saved.valid) {
		state.active = false;
		state.rolledBack = true;
		state.settled = false;
		state.reason = why;
		++state.rollbacks;
		return false;
	}

	const uint32_t curTrans = rd(kRegTransconf);
	if (curTrans != 0xFFFFFFFFu && (curTrans & (kEnable | kTransconfState))) {
		const uint32_t livePlane = rd(kRegPlaneCtl1);
		const uint32_t liveCur   = rd(kRegCurCntr);
		const bool livePlaneOn   = (livePlane != 0xFFFFFFFFu) && ((livePlane & kEnable) != 0u);
		const bool liveCurOn     = (liveCur != 0xFFFFFFFFu) && ((liveCur & kCurModeMask) != 0u);
		if (liveCurOn) {
			wr(kRegCurCntr, 0u);
			wr(kRegCurBase, ps.curBase);
		}
		if (livePlaneOn) {
			wr(kRegPlaneCtl1, livePlane & ~kEnable);
			wr(kRegPlaneSurf1, ps.planeSurf);
		}
		if (livePlaneOn || liveCurOn) (void)waitVblank(50u);

		// Display 14.00 BSpec: disable VRR TG before TRANSCONF off if currently enabled.
		const uint32_t liveVrrCtl = rd(kRegTransVrrCtl);
		if (liveVrrCtl != 0xFFFFFFFFu && (liveVrrCtl & kEnable) != 0u) {
			wr(kRegTransVrrCtl, liveVrrCtl & ~kEnable);
			(void)rd(kRegTransVrrCtl);
			(void)waitBits(kRegTransVrrStatus, kVrrStatusEnLive, 0u, kVrrOffTimeoutUs);
			const uint32_t livePush = rd(kRegTransPush);
			if (livePush != 0xFFFFFFFFu) {
				wr(kRegTransPush, livePush & ~(kTransPushEn | kTransPushSend));
				(void)rd(kRegTransPush);
			}
		}

		wr(kRegTransconf, curTrans & ~kEnable);
		(void)waitBits(kRegTransconf, kTransconfState, 0u, 100000u);
	}

	const uint32_t restoreMisc = pipeMiscFor8Bpc(state.saved.pipeMisc, planeWide);
	wr(kRegTransDdiFunc, state.saved.ddiFuncCtl & ~kEnable);
	(void)rd(kRegTransDdiFunc);
	wr(kRegPipeMisc, restoreMisc);
	wr(kRegTransDataM1, state.saved.dataM);
	wr(kRegTransDataN1, state.saved.dataN);
	wr(kRegTransMsaMisc, state.saved.msaMisc);
	wr(kRegTransDdiFunc, state.saved.ddiFuncCtl);
	(void)rd(kRegTransDdiFunc);
	if (state.saved.vrrWasOn) {
		// BSpec: intel_vrr_set_transcoder_timings after TRANS_DDI_FUNC_CTL, before TRANSCONF (ENABLE=0).
		wr(kRegTransVrrVmin, state.saved.vrrVmin);
		wr(kRegTransVrrVmax, state.saved.vrrVmax);
		wr(kRegTransVrrFlipline, state.saved.vrrFlipline);
		wr(kRegTransVrrCtl, state.saved.vrrCtl & ~kEnable);
		(void)rd(kRegTransVrrCtl);
	}

	wr(kRegTransconf, (state.saved.transconf & ~kTransconfState) | kEnable);
	(void)rd(kRegTransconf);
	const bool liveBack = waitBits(kRegTransconf, kTransconfState, kTransconfState, 100000u);
	if (liveBack && state.saved.vrrWasOn) {
		// Re-enable GOP Fixed-RR VRR TG while planes are still off (0 FIFO underrun risk).
		restoreFixedVrrTg(state.saved, rd, wr, waitBits);
	}

	if (ps.planeWasOn) {
		wr(kRegPlaneCtl1, ps.planeCtl);
		wr(kRegPlaneSurf1, ps.planeSurf);
	}
	if (ps.curWasOn) {
		wr(kRegCurCntr, ps.curCntr);
		wr(kRegCurPos, ps.curPos);
		wr(kRegCurBase, ps.curBase);
	}
	if (liveBack && (ps.planeWasOn || ps.curWasOn)) (void)waitVblank(50u);
	wr(kRegDePipeIir, kPipeFifoUnderrun);
	(void)rd(kRegDePipeIir);

	state.active = false;
	state.rolledBack = true;
	state.settled = false;
	state.reason = why;
	++state.rollbacks;
	return liveBack;
}

template<class Rd, class Wr, class WaitBits, class WaitVblank>
inline bool rollbackBpc10(State &state, Reason why, bool planeWide,
                          Rd rd, Wr wr, WaitBits waitBits, WaitVblank waitVblank) {
	const PlaneSnapshot ps = capturePlanes(rd);
	return rollbackBpc10WithPlanes(state, why, planeWide, ps, rd, wr, waitBits, waitVblank);
}

// Execute Display 14.00 BSpec safe transcoder BPC=8 -> BPC=10 (dither=0) reconfiguration with
// full pre-check, live verification, and automatic atomic rollback on any timeout/underrun/link-loss.
// DDI_BUF_CTL, PORT_BUF_CTL1, PHY/PLL, link rate/lanes, LINK_M/N, and eDP backlight stay powered.
template<class Rd, class Wr, class WaitBits, class WaitVblank, class CheckDpcd>
inline bool applyBpc10(State &state, const AdmissionInput &in, bool planeWide,
                       Rd rd, Wr wr, WaitBits waitBits, WaitVblank waitVblank, CheckDpcd checkDpcd) {
	state.optIn   = in.optIn;
	state.edidBpc = in.edidBpc;

	AdmissionInput gated = in;
	gated.rolledBack = in.rolledBack || state.rolledBack;

	Plan plan = {};
	if (!evaluateAdmission(gated, plan)) {
		state.active = false;
		state.settled = false;
		state.reason = plan.reason;
		return false;
	}
	state.lanes = plan.lanes;

	// Link is already 10-bpc RGB without DSC (e.g. firmware preserved across wake): no transcoder cycle needed.
	if (plan.reason == Reason::Already10Bpc) {
		const uint32_t curMisc = rd(kRegPipeMisc);
		const uint32_t wantMisc = pipeMiscFor10Bpc(curMisc);
		if (curMisc != 0xFFFFFFFFu && curMisc != wantMisc) wr(kRegPipeMisc, wantMisc);
		state.active = true;
		state.settled = true;
		state.reason = Reason::Ok;
		return true;
	}

	++state.attempts;
	state.saved = plan.saved;

	const PlaneSnapshot ps = capturePlanes(rd);

	auto restorePlanesOnly = [&]() {
		if (ps.planeWasOn) {
			wr(kRegPlaneCtl1, ps.planeCtl);
			wr(kRegPlaneSurf1, ps.planeSurf);
		}
		if (ps.curWasOn) {
			wr(kRegCurCntr, ps.curCntr);
			wr(kRegCurPos, ps.curPos);
			wr(kRegCurBase, ps.curBase);
		}
	};

	// Step 1: Disable active planes & wait for VBlank so planes latch off cleanly before transcoder off.
	if (ps.curWasOn) {
		wr(kRegCurCntr, 0u);
		wr(kRegCurBase, ps.curBase);
	}
	if (ps.planeWasOn) {
		wr(kRegPlaneCtl1, ps.planeCtl & ~kEnable);
		wr(kRegPlaneSurf1, ps.planeSurf);
	}
	if ((ps.planeWasOn || ps.curWasOn) && !waitVblank(50u)) {
		restorePlanesOnly();
		state.active = false;
		state.rolledBack = true;
		state.settled = false;
		state.reason = Reason::PlaneOffTimeout;
		++state.rollbacks;
		return false;
	}

	// Step 1b: Display 14.00 BSpec (intel_vrr_tg_disable): if GOP Fixed-RR VRR TG is active,
	// clear TRANS_VRR_CTL[31], wait for TRANS_VRR_STATUS[27] (VRR_EN_LIVE) == 0 (up to 250 ms),
	// then clear TRANS_PUSH[31:30] before disabling TRANSCONF. On timeout, NEVER touch TRANSCONF.
	const uint32_t curVrrCtl = rd(kRegTransVrrCtl);
	const bool vrrLiveNow = plan.saved.vrrWasOn || (curVrrCtl != 0xFFFFFFFFu && (curVrrCtl & kEnable) != 0u);
	if (vrrLiveNow) {
		const uint32_t vrrBase = (curVrrCtl != 0xFFFFFFFFu) ? curVrrCtl : plan.saved.vrrCtl;
		wr(kRegTransVrrCtl, vrrBase & ~kEnable);
		(void)rd(kRegTransVrrCtl);
		if (!waitBits(kRegTransVrrStatus, kVrrStatusEnLive, 0u, kVrrOffTimeoutUs)) {
			// VRR TG did not go idle; never touch TRANSCONF or DDI. Restore VRR & planes and lock out.
			if (plan.saved.vrrWasOn) {
				wr(kRegTransPush, plan.saved.transPush & ~kTransPushSend);
				wr(kRegTransVrrCtl, plan.saved.vrrCtl);
			} else {
				wr(kRegTransVrrCtl, vrrBase);
			}
			(void)rd(kRegTransVrrCtl);
			restorePlanesOnly();
			state.active = false;
			state.rolledBack = true;
			state.settled = false;
			state.reason = Reason::VrrOffTimeout;
			++state.rollbacks;
			return false;
		}
		const uint32_t curPush = rd(kRegTransPush);
		const uint32_t pushBase = (curPush != 0xFFFFFFFFu) ? curPush : plan.saved.transPush;
		wr(kRegTransPush, pushBase & ~(kTransPushEn | kTransPushSend));
		(void)rd(kRegTransPush);
	}

	// Step 2: Disable TRANSCONF and wait for hardware state == 0 (up to 100 ms).
	wr(kRegTransconf, plan.saved.transconf & ~kEnable);
	if (!waitBits(kRegTransconf, kTransconfState, 0u, 100000u)) {
		// Transcoder did not go idle; restore TRANSCONF, GOP VRR TG (if originally on) & planes without touching DDI/DATA_M.
		wr(kRegTransconf, (plan.saved.transconf & ~kTransconfState) | kEnable);
		(void)rd(kRegTransconf);
		if (plan.saved.vrrWasOn) {
			restoreFixedVrrTg(plan.saved, rd, wr, waitBits);
		}
		restorePlanesOnly();
		state.active = false;
		state.rolledBack = true;
		state.settled = false;
		state.reason = Reason::TransOffTimeout;
		++state.rollbacks;
		return false;
	}

	// Step 3: Disable TRANS_DDI_FUNC_CTL bit 31, reprogram PIPE_MISC / DATA_M1 / DATA_N1 / MSA_MISC,
	// then re-enable TRANS_DDI_FUNC_CTL with BPC=10 (DDI_BUF_CTL / PHY / PLL stay continuously active).
	wr(kRegTransDdiFunc, plan.targetDdiFuncCtl & ~kEnable);
	(void)rd(kRegTransDdiFunc);
	wr(kRegPipeMisc, plan.targetPipeMisc);
	wr(kRegTransDataM1, plan.targetDataM);
	wr(kRegTransDataN1, plan.targetDataN);
	wr(kRegTransMsaMisc, plan.targetMsaMisc);
	wr(kRegTransDdiFunc, plan.targetDdiFuncCtl | kEnable);
	(void)rd(kRegTransDdiFunc);
	if (plan.saved.vrrWasOn) {
		// Display 14.00 (intel_vrr_always_use_vrr_tg == false): keep Legacy Fixed-RR TG after
		// 10-bpc modeset with fixed VMIN/VMAX/FLIPLINE = fVT - 1 and VRR_CTL[31] = 0 (BSpec: after
		// TRANS_DDI_FUNC_CTL, before TRANSCONF). Matches Linux i915/xe MTL eDP fixed-RR state.
		wr(kRegTransVrrVmin, plan.saved.vrrVmin);
		wr(kRegTransVrrVmax, plan.saved.vrrVmax);
		wr(kRegTransVrrFlipline, plan.saved.vrrFlipline);
		wr(kRegTransVrrCtl, plan.saved.vrrCtl & ~kEnable);
		(void)rd(kRegTransVrrCtl);
	}

	// Step 4: Re-enable TRANSCONF and wait for hardware state == 1 (up to 100 ms).
	wr(kRegTransconf, (plan.saved.transconf & ~kTransconfState) | kEnable);
	(void)rd(kRegTransconf);
	if (!waitBits(kRegTransconf, kTransconfState, kTransconfState, 100000u)) {
		(void)rollbackBpc10WithPlanes(state, Reason::TransOnTimeout, planeWide, ps, rd, wr, waitBits, waitVblank);
		return false;
	}

	// Step 5: Re-enable planes and wait 1 VBlank for plane latch.
	restorePlanesOnly();
	if (ps.planeWasOn || ps.curWasOn) (void)waitVblank(50u);

	// Step 6: Clear any transition FIFO underrun (W1C), then verify 3 live frames with 0 underruns + DPCD lock.
	wr(kRegDePipeIir, kPipeFifoUnderrun);
	(void)rd(kRegDePipeIir);
	const uint32_t f0 = rd(kRegFrmCount);
	for (unsigned i = 0; i < 3u; ++i) (void)waitVblank(25u);
	const uint32_t f1    = rd(kRegFrmCount);
	const uint32_t conf  = rd(kRegTransconf);
	const uint32_t ddi   = rd(kRegTransDdiFunc);
	const uint32_t msa   = rd(kRegTransMsaMisc);
	const uint32_t misc  = rd(kRegPipeMisc);
	const uint32_t dm    = rd(kRegTransDataM1);
	const uint32_t iir   = rd(kRegDePipeIir);

	Reason fail = Reason::Ok;
	if ((conf & (kEnable | kTransconfState)) != (kEnable | kTransconfState)) {
		fail = Reason::VerifyTransOff;
	} else if ((ddi & (kEnable | kFuncBpcMask)) != (kEnable | kFuncBpc10) ||
	           (msa & kMsaRgbCheckMask) != kMsaBpc10 ||
	           (misc & kPipeMiscColorMask) != kPipeMiscBpc10 ||
	           dm != plan.targetDataM) {
		fail = Reason::VerifyRegMismatch;
	} else if ((uint32_t)(f1 - f0) < 2u) {
		fail = Reason::VerifyFrameStall;
	} else if ((iir & kPipeFifoUnderrun) != 0u) {
		fail = Reason::VerifyUnderrun;
	} else if (!checkDpcd(plan.lanes)) {
		fail = Reason::VerifyDpcdLost;
	}

	if (fail != Reason::Ok) {
		(void)rollbackBpc10WithPlanes(state, fail, planeWide, ps, rd, wr, waitBits, waitVblank);
		return false;
	}

	state.active = true;
	state.settled = false;
	state.activeSinceFrame = f1;
	state.reason = Reason::Ok;
	return true;
}

} // namespace xebpc10
