// SPDX-License-Identifier: MIT
// IntelXePsr.hpp: Display 14.00 (Meteor Lake) eDP PSR1/PSR2 capability parser,
// register definitions, and conservative PSR1-first control state machine.
// Header-only and host-testable (no STL/alloc).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xepsr {

// ---- DPCD addresses & bitfields (VESA eDP 1.4b / 1.5) -----------------------------------------------
constexpr uint32_t DP_RECEIVER_ALPM_CAP = 0x02Eu;
constexpr uint8_t  DP_ALPM_CAP          = 0x01u;
constexpr uint8_t  DP_ALPM_AUX_LESS_CAP = 0x04u;

constexpr uint32_t DP_PSR_SUPPORT = 0x070u;
constexpr uint8_t  DP_PSR_NONE                     = 0x00u;
constexpr uint8_t  DP_PSR_IS_SUPPORTED             = 0x01u;
constexpr uint8_t  DP_PSR2_IS_SUPPORTED            = 0x02u;
constexpr uint8_t  DP_PSR2_WITH_Y_COORD_SUPPORTED  = 0x03u;
constexpr uint8_t  DP_PSR2_WITH_Y_COORD_ET_SUPPORT = 0x04u;

constexpr uint32_t DP_PSR_CAPS = 0x071u;
constexpr uint8_t  DP_PSR_NO_TRAIN_ON_EXIT              = 0x01u;
constexpr uint8_t  DP_PSR_SETUP_TIME_MASK               = 0x0Eu;
constexpr uint8_t  DP_PSR2_SU_Y_COORDINATE_REQUIRED     = 0x10u;
constexpr uint8_t  DP_PSR2_SU_GRANULARITY_REQUIRED      = 0x20u;
constexpr uint8_t  DP_PSR2_SU_AUX_FRAME_SYNC_NOT_NEEDED = 0x40u;

constexpr uint32_t DP_PSR_EN_CFG = 0x170u;
constexpr uint8_t  DP_PSR_ENABLE                    = 0x01u;
constexpr uint8_t  DP_PSR_MAIN_LINK_ACTIVE          = 0x02u;
constexpr uint8_t  DP_PSR_CRC_VERIFICATION          = 0x04u;
constexpr uint8_t  DP_PSR_FRAME_CAPTURE             = 0x08u;
constexpr uint8_t  DP_PSR_SU_REGION_SCANLINE_CAP    = 0x10u;
constexpr uint8_t  DP_PSR_IRQ_HPD_WITH_CRC_ERRORS   = 0x20u;
constexpr uint8_t  DP_PSR_ENABLE_PSR2               = 0x40u;

// ---- Display 12+/14.00 (Meteor Lake) transcoder/pipe PSR registers ----------------------------------
constexpr uint32_t EDP_PSR_CTL(int t)    { return 0x60800u + uint32_t(t) * 0x1000u; }
constexpr uint32_t EDP_PSR_IMR(int t)    { return 0x60814u + uint32_t(t) * 0x1000u; }
constexpr uint32_t EDP_PSR_IIR(int t)    { return 0x60818u + uint32_t(t) * 0x1000u; }
constexpr uint32_t EDP_PSR_STATUS(int t) { return 0x60840u + uint32_t(t) * 0x1000u; }
constexpr uint32_t EDP_PSR_DEBUG(int t)  { return 0x60860u + uint32_t(t) * 0x1000u; }
constexpr uint32_t EDP_PSR2_CTL(int t)   { return 0x60900u + uint32_t(t) * 0x1000u; }
constexpr uint32_t EDP_PSR2_STATUS(int t){ return 0x60940u + uint32_t(t) * 0x1000u; }
constexpr uint32_t CURSURFLIVE(int p)    { return 0x700ACu + uint32_t(p) * 0x1000u; }

// EDP_PSR_CTL bits (Display 12+/14.00, Linux intel_psr_regs.h)
constexpr uint32_t kPsrEnable                  = 1u << 31;
constexpr uint32_t kPsrRestorePsrActiveCtxMask = 1u << 29;
constexpr uint32_t kPsrLinkStandby             = 1u << 27;
constexpr uint32_t kPsrMaxSleepShift           = 20u;
constexpr uint32_t kPsrCrcEnable               = 1u << 10;
constexpr uint32_t kPsrTp2Tp3TimeShift         = 8u;
constexpr uint32_t kPsrTp4TimeShift            = 6u;
constexpr uint32_t kPsrTp1TimeShift            = 4u;
constexpr uint32_t kPsrTpTime0Us               = 3u;
constexpr uint32_t kPsrTpTime100Us             = 1u;
constexpr uint32_t kPsrTpTime500Us             = 0u;
constexpr uint32_t kPsrTp4Time0Us              = kPsrTpTime0Us << kPsrTp4TimeShift;
constexpr uint32_t kPsrIdleFramesMask          = 0xFu;
constexpr uint32_t kDefaultIdleFrames          = 6u;
constexpr uint32_t kDefaultMaxSleepFrames      = 5u;

// EDP_PSR_STATUS state field (bits 31:29)
constexpr uint32_t kPsrStatusStateShift  = 29u;
constexpr uint32_t kPsrStatusStateMask   = 7u << kPsrStatusStateShift;
constexpr uint32_t kPsrStateIdle         = 0u;
constexpr uint32_t kPsrStateSrdOnAck     = 1u;
constexpr uint32_t kPsrStateSrdEnt       = 2u;
constexpr uint32_t kPsrStateBufOff       = 3u;
constexpr uint32_t kPsrStateBufOn        = 4u;
constexpr uint32_t kPsrStateAuxAck       = 5u;
constexpr uint32_t kPsrStateSrdOffAck    = 6u;
constexpr uint32_t kPsrStateSrdEntOn     = 7u;

// EDP_PSR_DEBUG mask bits (Display 12+/14.00, Linux intel_psr_regs.h)
constexpr uint32_t kPsrDebugMaskDispRegWrite = 1u << 16;
constexpr uint32_t kPsrDebugMaskHpd          = 1u << 25;
constexpr uint32_t kPsrDebugMaskMemup        = 1u << 26;
constexpr uint32_t kPsrDebugMaskLpsp         = 1u << 27;
constexpr uint32_t kPsrDebugMaskMaxSleep     = 1u << 28;

// EDP_PSR_IMR / IIR (transcoder-scoped on Display 12+/14.00)
constexpr uint32_t kPsrIrqPreEntry  = 1u << 0;
constexpr uint32_t kPsrIrqPostExit  = 1u << 1;
constexpr uint32_t kPsrIrqError     = 1u << 2;
constexpr uint32_t kPsrIrqAll       = kPsrIrqPreEntry | kPsrIrqPostExit | kPsrIrqError;

// EDP_PSR2_CTL / STATUS bits (Display 12+/14.00, Linux intel_psr_regs.h)
constexpr uint32_t kPsr2Enable            = 1u << 31;
constexpr uint32_t kPsr2SuTrackEnable     = 1u << 30;
constexpr uint32_t kPsr2BlockCountMask    = 1u << 28;
constexpr uint32_t kPsr2YCoordEnable      = 1u << 25; // Display 10-12 only. On MTL this selects prior-scanline SDP.
constexpr uint32_t kPsr2StatusStateShift  = 28u;
constexpr uint32_t kPsr2StatusStateMask   = 0xFu << kPsr2StatusStateShift;
constexpr uint32_t kPsr2StateIdle         = 0u;
constexpr uint32_t kPsr2StateDeepSleep    = 8u;
constexpr uint32_t kPsr2StateSleep        = 3u;
constexpr uint32_t kPsr2StateFastSleep    = 7u;

// VRR hardware mutual-exclusion bits (TRANS_VRR_CTL / TRANS_VRR_STATUS)
constexpr uint32_t kVrrCtlEnableBit       = 1u << 31;
constexpr uint32_t kVrrStatusLiveBit      = 1u << 27;

constexpr uint32_t kDefaultWaitTimeoutUs  = 25000u;
constexpr uint32_t kPollFastStepUs        = 100u;
constexpr uint32_t kPollSlowStepUs        = 1000u;
constexpr uint32_t kPollFastIterations    = 5u;
constexpr uint32_t kMtlMaxPsr2Width       = 5120u;

enum class Reason : uint32_t {
	Ok = 0,
	OptInDisabled,
	NotEligiblePlatform,
	UnsupportedSink,
	SetupTimeExceedsVblank,
	BlockedByVrr,
	HwInaccessible,
	AuxFailed,
	DisableTimeout,
	DcNotOff,
	ReadbackFailed,
	SourceError,
	BlockedByOutput,
};

inline const char *reasonName(Reason r) {
	switch (r) {
	case Reason::Ok:                     return "ok";
	case Reason::OptInDisabled:          return "opt-in-disabled";
	case Reason::NotEligiblePlatform:    return "not-eligible";
	case Reason::UnsupportedSink:        return "unsupported-sink";
	case Reason::SetupTimeExceedsVblank: return "setup-exceeds-vblank";
	case Reason::BlockedByVrr:           return "blocked-by-vrr";
	case Reason::HwInaccessible:         return "hw-inaccessible";
	case Reason::AuxFailed:              return "aux-failed";
	case Reason::DisableTimeout:         return "disable-timeout";
	case Reason::DcNotOff:               return "dc-not-off";
	case Reason::ReadbackFailed:         return "readback-failed";
	case Reason::SourceError:            return "source-error";
	case Reason::BlockedByOutput:        return "output-busy";
	}
	return "unknown";
}

struct Caps {
	uint8_t raw070                 = 0;
	uint8_t raw071                 = 0;
	uint8_t raw02e                 = 0;
	uint8_t version                = 0; // 0..4
	uint8_t setupTimeCode          = 0;
	uint16_t setupTimeUs           = 330;
	bool valid                     = false;
	bool psr1Supported             = false;
	bool psr2Supported             = false;
	bool yCoordSupported           = false;
	bool earlyTransportSupported   = false;
	bool noTrainOnExit             = false;
	bool yCoordRequired            = false;
	bool suGranularityRequired     = false;
	bool auxFrameSyncNotNeeded     = false;
	bool alpmSupported             = false;
	bool alpmAuxLessSupported      = false;
};

struct Psr2Check {
	bool ready              = false;
	bool needsYCoord        = false;
	bool needsGranularity   = false;
	const char *reason      = "unsupported";
};

struct State {
	bool optInEnabled       = false;
	bool active             = false;
	bool psr2Active         = false;
	bool vrrBlocked         = false;
	uint32_t enables        = 0;
	uint32_t disables       = 0;
	uint32_t exits          = 0;
	uint32_t exitTimeouts   = 0;
	uint32_t auxFailures    = 0;
	uint32_t lastCtl        = 0;
	uint32_t lastStatus     = 0;
	uint8_t lastDpcd170     = 0;
	Reason lastReason       = Reason::OptInDisabled;
};

inline uint16_t setupTimeUsFromCode(uint8_t code) {
	static constexpr uint16_t kTable[8] = { 330, 275, 220, 165, 110, 55, 0, 330 };
	return kTable[code & 7u];
}

inline Caps parseCaps(uint8_t d070, uint8_t d071, bool valid070, bool valid071,
                      uint8_t d02e = 0, bool valid02e = false) {
	Caps c = {};
	c.raw070 = d070;
	c.raw071 = d071;
	c.raw02e = d02e;
	if (!valid070 || !valid071) return c;
	c.valid = true;
	c.version = d070;
	c.psr1Supported = (d070 >= DP_PSR_IS_SUPPORTED && d070 <= DP_PSR2_WITH_Y_COORD_ET_SUPPORT);
	c.psr2Supported = (d070 >= DP_PSR2_IS_SUPPORTED && d070 <= DP_PSR2_WITH_Y_COORD_ET_SUPPORT);
	c.yCoordSupported = (d070 >= DP_PSR2_WITH_Y_COORD_SUPPORTED && d070 <= DP_PSR2_WITH_Y_COORD_ET_SUPPORT);
	c.earlyTransportSupported = (d070 == DP_PSR2_WITH_Y_COORD_ET_SUPPORT);
	c.noTrainOnExit = (d071 & DP_PSR_NO_TRAIN_ON_EXIT) != 0;
	c.setupTimeCode = uint8_t((d071 & DP_PSR_SETUP_TIME_MASK) >> 1);
	c.setupTimeUs = setupTimeUsFromCode(c.setupTimeCode);
	c.yCoordRequired = (d071 & DP_PSR2_SU_Y_COORDINATE_REQUIRED) != 0;
	c.suGranularityRequired = (d071 & DP_PSR2_SU_GRANULARITY_REQUIRED) != 0;
	c.auxFrameSyncNotNeeded = (d071 & DP_PSR2_SU_AUX_FRAME_SYNC_NOT_NEEDED) != 0;
	if (valid02e) {
		c.alpmSupported = (d02e & DP_ALPM_CAP) != 0;
		c.alpmAuxLessSupported = (d02e & DP_ALPM_AUX_LESS_CAP) != 0;
	}
	return c;
}

inline Psr2Check validatePsr2Params(const Caps &caps, uint32_t width, uint32_t height,
                                    uint32_t vblankUs, uint32_t suXGran = 4u, uint32_t suYGran = 1u) {
	Psr2Check r = {};
	r.needsYCoord = caps.yCoordRequired;
	r.needsGranularity = caps.suGranularityRequired;
	if (!caps.valid || !caps.psr2Supported) { r.reason = "sink-no-psr2"; return r; }
	if (caps.yCoordRequired && !caps.yCoordSupported) { r.reason = "y-coord-mismatch"; return r; }
	if (width == 0 || height == 0 || width > kMtlMaxPsr2Width) { r.reason = "width-out-of-range"; return r; }
	if (caps.setupTimeUs > vblankUs) { r.reason = "setup-exceeds-vblank"; return r; }
	if (caps.suGranularityRequired && (suXGran == 0 || suYGran == 0 || (width % suXGran) != 0 || (height % suYGran) != 0)) {
		r.reason = "granularity-mismatch";
		return r;
	}
	r.ready = true;
	r.reason = "ok";
	return r;
}

inline bool isVrrBusy(bool vrrOn, bool vrrArming, bool rollbackPending,
                      uint32_t transVrrCtl, uint32_t transVrrStatus) {
	if (vrrOn || vrrArming || rollbackPending) return true;
	if (transVrrCtl == ~0u || transVrrStatus == ~0u) return true;
	return (transVrrCtl & kVrrCtlEnableBit) != 0 || (transVrrStatus & kVrrStatusLiveBit) != 0;
}

inline bool canEnable(const Caps &caps, bool uma, bool internalPanel, int pipe,
                      bool vrrBusy, bool optInEnabled, uint32_t vblankUs, Reason *outReason = nullptr) {
	auto fail = [&](Reason r) {
		if (outReason) *outReason = r;
		return false;
	};
	if (!optInEnabled) return fail(Reason::OptInDisabled);
	if (!uma || !internalPanel || pipe != 0) return fail(Reason::NotEligiblePlatform);
	if (vrrBusy) return fail(Reason::BlockedByVrr);
	if (!caps.valid || !caps.psr1Supported) return fail(Reason::UnsupportedSink);
	if (vblankUs == 0 || caps.setupTimeUs > vblankUs) return fail(Reason::SetupTimeExceedsVblank);
	if (outReason) *outReason = Reason::Ok;
	return true;
}

// Conservative PSR1-first policy: keep main link active (standby) so exit never requires
// link retraining or causes first-frame flicker, especially when DP_PSR_NO_TRAIN_ON_EXIT=0.
inline uint8_t dpcdConfigForPsr1(const Caps &caps, bool crcVerify = true) {
	(void)caps;
	uint8_t cfg = DP_PSR_ENABLE | DP_PSR_MAIN_LINK_ACTIVE;
	if (crcVerify) cfg |= DP_PSR_CRC_VERIFICATION;
	return cfg;
}

inline uint32_t psr1CtlValue(const Caps &caps, uint32_t idleFrames = kDefaultIdleFrames,
                             bool crcVerify = true, uint32_t existingCtl = 0u) {
	(void)caps;
	if (idleFrames < 1u) idleFrames = 1u;
	if (idleFrames > kPsrIdleFramesMask) idleFrames = kPsrIdleFramesMask;
	uint32_t ctl = (existingCtl & kPsrRestorePsrActiveCtxMask) |
	               kPsrEnable | kPsrLinkStandby |
	               (kDefaultMaxSleepFrames << kPsrMaxSleepShift) |
	               (kPsrTpTime0Us << kPsrTp2Tp3TimeShift) |
	               kPsrTp4Time0Us |
	               (kPsrTpTime0Us << kPsrTp1TimeShift) |
	               (idleFrames & kPsrIdleFramesMask);
	if (crcVerify) ctl |= kPsrCrcEnable;
	return ctl;
}

inline uint32_t psrDebugMask(bool maskDispRegWrite = false) {
	uint32_t m = kPsrDebugMaskLpsp | kPsrDebugMaskMemup | kPsrDebugMaskHpd | kPsrDebugMaskMaxSleep;
	if (maskDispRegWrite) m |= kPsrDebugMaskDispRegWrite;
	return m;
}

inline uint32_t psr1State(uint32_t status) {
	return (status & kPsrStatusStateMask) >> kPsrStatusStateShift;
}

inline uint32_t psr2State(uint32_t status) {
	return (status & kPsr2StatusStateMask) >> kPsr2StatusStateShift;
}

inline bool isPsr1Idle(uint32_t status) {
	return status != ~0u && psr1State(status) == kPsrStateIdle;
}

inline bool isPsr2Idle(uint32_t status) {
	return status != ~0u && psr2State(status) == kPsr2StateIdle;
}

// True when hardware is actively in PSR self-refresh (used by FrameTrace to distinguish
// PSR power-saving idle from real dropped frames).
inline bool isIdleFromHardware(uint32_t psrCtl, uint32_t psrStatus,
                               uint32_t psr2Ctl, uint32_t psr2Status) {
	if (psrCtl != ~0u && psrStatus != ~0u && (psrCtl & kPsrEnable)) {
		const uint32_t s = psr1State(psrStatus);
		if (s == kPsrStateSrdEnt || s == kPsrStateSrdEntOn || s == kPsrStateSrdOnAck || s == kPsrStateBufOff)
			return true;
	}
	if (psr2Ctl != ~0u && psr2Status != ~0u && (psr2Ctl & kPsr2Enable)) {
		const uint32_t s2 = psr2State(psr2Status);
		if (s2 == kPsr2StateDeepSleep || s2 == kPsr2StateSleep || s2 == kPsr2StateFastSleep)
			return true;
	}
	return false;
}

template <class ReadMmio, class DelayUs>
inline bool waitIdle(int pipe, ReadMmio &&read, DelayUs &&delayUs,
                     uint32_t maxWaitUs = kDefaultWaitTimeoutUs, uint32_t *lastStatusOut = nullptr) {
	uint32_t waited = 0;
	uint32_t iters = 0;
	for (;;) {
		const uint32_t s1 = read(EDP_PSR_STATUS(pipe));
		const uint32_t s2 = read(EDP_PSR2_STATUS(pipe));
		if (lastStatusOut) *lastStatusOut = s1;
		if (s1 == ~0u || s2 == ~0u) return false;
		if (isPsr1Idle(s1) && isPsr2Idle(s2)) return true;
		if (waited >= maxWaitUs) return false;
		const uint32_t preferred = (iters < kPollFastIterations) ? kPollFastStepUs : kPollSlowStepUs;
		const uint32_t rem = maxWaitUs - waited;
		const uint32_t step = (rem < preferred) ? rem : preferred;
		delayUs(step);
		waited += step;
		++iters;
	}
}

template <class ReadMmio, class WriteMmio, class AuxWrite, class DelayUs>
inline bool enablePsr1(int pipe, const Caps &caps, State &st,
                       ReadMmio &&read, WriteMmio &&write, AuxWrite &&auxWrite, DelayUs &&delayUs,
                       uint32_t idleFrames = kDefaultIdleFrames, bool crcVerify = true,
                       uint32_t maxWaitUs = kDefaultWaitTimeoutUs) {
	if (pipe != 0) {
		st.lastReason = Reason::NotEligiblePlatform;
		return false;
	}
	const uint32_t ctl0 = read(EDP_PSR_CTL(pipe));
	const uint32_t ctl2 = read(EDP_PSR2_CTL(pipe));
	if (ctl0 == ~0u || ctl2 == ~0u) {
		st.lastReason = Reason::HwInaccessible;
		return false;
	}
	// Ensure any inherited PSR1/PSR2 state is idle before reconfiguring.
	if ((ctl0 & kPsrEnable) || (ctl2 & kPsr2Enable)) {
		if (ctl0 & kPsrEnable) write(EDP_PSR_CTL(pipe), ctl0 & ~kPsrEnable);
		if (ctl2 & kPsr2Enable) write(EDP_PSR2_CTL(pipe), ctl2 & ~kPsr2Enable);
		if (!waitIdle(pipe, read, delayUs, maxWaitUs, &st.lastStatus)) {
			++st.exitTimeouts;
			st.active = false;
			st.lastReason = Reason::DisableTimeout;
			return false;
		}
	}

	// Mask PSR interrupts and clear any stale sticky status bits.
	write(EDP_PSR_IMR(pipe), kPsrIrqAll);
	write(EDP_PSR_IIR(pipe), kPsrIrqAll);

	// Linux _psr_enable_sink: program sink config bits before asserting DP_PSR_ENABLE.
	const uint8_t dpcdCfg = dpcdConfigForPsr1(caps, crcVerify);
	const uint8_t dpcdPre = uint8_t(dpcdCfg & ~DP_PSR_ENABLE);
	if (!auxWrite(DP_PSR_EN_CFG, dpcdPre) || !auxWrite(DP_PSR_EN_CFG, dpcdCfg)) {
		++st.auxFailures;
		st.active = false;
		st.lastReason = Reason::AuxFailed;
		return false;
	}
	st.lastDpcd170 = dpcdCfg;

	// Leave DISP_REG_WRITE (bit 16) unmasked so plane/cursor register updates wake PSR automatically.
	write(EDP_PSR_DEBUG(pipe), psrDebugMask(false));
	const uint32_t curCtl = read(EDP_PSR_CTL(pipe));
	if (curCtl == ~0u) {
		st.active = false;
		st.lastReason = Reason::HwInaccessible;
		return false;
	}
	const uint32_t ctl = psr1CtlValue(caps, idleFrames, crcVerify, curCtl);
	write(EDP_PSR_CTL(pipe), ctl);
	st.lastCtl = ctl;
	st.lastStatus = read(EDP_PSR_STATUS(pipe));
	st.active = true;
	st.psr2Active = false;
	st.vrrBlocked = false;
	++st.enables;
	st.lastReason = Reason::Ok;
	return true;
}

template <class ReadMmio, class WriteMmio, class AuxWrite, class DelayUs>
inline bool disable(int pipe, State &st,
                    ReadMmio &&read, WriteMmio &&write, AuxWrite &&auxWrite, DelayUs &&delayUs,
                    uint32_t maxWaitUs = kDefaultWaitTimeoutUs) {
	if (pipe != 0) {
		st.active = false;
		st.psr2Active = false;
		st.lastReason = Reason::NotEligiblePlatform;
		return false;
	}
	const uint32_t ctl1 = read(EDP_PSR_CTL(pipe));
	const uint32_t ctl2 = read(EDP_PSR2_CTL(pipe));
	if (ctl1 == ~0u || ctl2 == ~0u) {
		st.active = false;
		st.psr2Active = false;
		st.lastReason = Reason::HwInaccessible;
		return false;
	}
	if (ctl1 & kPsrEnable) write(EDP_PSR_CTL(pipe), ctl1 & ~kPsrEnable);
	if (ctl2 & kPsr2Enable) write(EDP_PSR2_CTL(pipe), ctl2 & ~kPsr2Enable);

	const bool idleOk = waitIdle(pipe, read, delayUs, maxWaitUs, &st.lastStatus);
	write(EDP_PSR_IMR(pipe), kPsrIrqAll);
	write(EDP_PSR_IIR(pipe), kPsrIrqAll);

	const bool auxOk = auxWrite(DP_PSR_EN_CFG, 0u);
	if (!auxOk) ++st.auxFailures;
	else st.lastDpcd170 = 0u;

	st.lastCtl = read(EDP_PSR_CTL(pipe));
	st.active = false;
	st.psr2Active = false;
	++st.disables;
	if (!idleOk) {
		++st.exitTimeouts;
		st.lastReason = Reason::DisableTimeout;
		return false;
	}
	if (!auxOk) {
		st.lastReason = Reason::AuxFailed;
		return false;
	}
	st.lastReason = Reason::Ok;
	return true;
}

// Non-blocking hardware PSR exit nudge on plane flip / cursor update:
// writing CURSURFLIVE with its live value wakes PSR without visual artifact or sleeping.
template <class ReadMmio, class WriteMmio>
inline bool triggerExit(int pipe, ReadMmio &&read, WriteMmio &&write) {
	if (pipe != 0) return false;
	const uint32_t live = read(CURSURFLIVE(pipe));
	if (live == ~0u) return false;
	write(CURSURFLIVE(pipe), live);
	return true;
}

} // namespace xepsr
