// SPDX-License-Identifier: MIT
/*
 * Meteor Lake (Display 14.00 / Xe_LPD+) Type-C Subsystem (TCSS / FIA) and
 * HDMI TMDS / GMBUS foundation model.
 *
 * Register offsets, bit fields, FIA ownership / safe-mode transitions, and
 * MTP GMBUS pin mappings follow Linux drivers/gpu/drm/i915/display:
 *   - intel_tc.c (xelpdp_tc_phy_ops, adlp_tc_phy_ops, intel_tc_port_update_mode)
 *   - intel_tc_phy_regs.h / intel_mg_phy_regs.h (FIA1/FIA2 DFLEX* registers)
 *   - intel_cx0_phy_regs.h (XELPDP_PORT_BUF_CTL1 ownership/TBT/reversal bits)
 *   - intel_gmbus.c (gmbus_pins_mtp)
 *   - intel_hdmi.c (TMDS 340 MHz SCDC scrambling & 600 MHz HDMI 2.0 limits)
 *
 * Pure C++17, header-only, zero allocation, zero kernel/libc runtime deps so
 * the exact same logic compiles into IntelXeFB.kext and host unit tests.
 * Strictly isolated from BMG / Arc B580 (Display 14.01, discrete GPU).
 */
#ifndef INTELXETC_HPP
#define INTELXETC_HPP

#include <stdint.h>

namespace intelxetc {

// ---- Platform guard: Display 14.00 (Meteor Lake UMA) only ----------------------------------------------------------
// GMD_ID (0x510A0): bits 31:22 major version, bits 21:14 minor version.
// MTL Xe_LPD+ is 14.00 (integrated); BMG Xe2_HPD is 14.01 (discrete, no FIA/TCSS).
constexpr uint32_t kGmdMajorShift = 22;
constexpr uint32_t kGmdMinorShift = 14;

constexpr uint32_t displayMajor(uint32_t gmd) { return (gmd >> kGmdMajorShift) & 0x3FFu; }
constexpr uint32_t displayMinor(uint32_t gmd) { return (gmd >> kGmdMinorShift) & 0xFFu; }

constexpr bool isMtlDisplay14_00(bool isDgpu, uint32_t gmd) {
	return !isDgpu && displayMajor(gmd) == 14u && displayMinor(gmd) == 0u;
}

// ---- MTL Display 14.00 Port / PHY / FIA topology -------------------------------------------------------------------
// enum port values match IntelXeLink / IntelXeDisplayPlan / Linux intel_display_limits.h:
//   A = 0 (eDP/DP, C10), B = 1 (HDMI/DP, C10), TC1 = 3 .. TC4 = 6 (C20 + FIA0/FIA1).
// PORT_C (2) does not exist on MTL.
constexpr int kPortA   = 0;
constexpr int kPortB   = 1;
constexpr int kPortTc1 = 3;
constexpr int kPortTc2 = 4;
constexpr int kPortTc3 = 5;
constexpr int kPortTc4 = 6;

enum class PhyKind : uint8_t {
	kNone = 0,
	kC10  = 1, // DDI A (eDP), DDI B (HDMI/DP)
	kC20  = 2, // TC1..TC4 (Type-C / Legacy / TBT)
};

struct PortInfo {
	int port        = -1; // enum port (0, 1, 3..6)
	int phy         = -1; // PHY_A(0), PHY_B(1), PHY_F..I(5..8)
	PhyKind phyKind = PhyKind::kNone;
	bool isTc       = false;
	int tcPort      = -1; // 0..3 for TC1..TC4, -1 otherwise
	int fia         = -1; // 0 (FIA0 / Linux FIA1) for TC1-2, 1 (FIA1 / Linux FIA2) for TC3-4
	int fiaIdx      = -1; // 0 or 1 within modular FIA
	uint32_t aux    = 0;  // AUX_CH_CTL offset
	uint32_t ddiSel = 0;  // TRANS_DDI_FUNC_CTL port select (port + 1)
	uint32_t clkSel = 0;  // TRANS_CLK_SEL ((phy + 1) << 28)
	uint8_t gmbusPin = 0; // MTP GMBUS0 pin index (intel_gmbus.c gmbus_pins_mtp)
	const char *name = "";
};

constexpr bool isValidMtlPort(int port) {
	return port == kPortA || port == kPortB || (port >= kPortTc1 && port <= kPortTc4);
}

constexpr bool isMtlTcPort(int port) {
	return port >= kPortTc1 && port <= kPortTc4;
}

// Fill PortInfo for Meteor Lake Display 14.00. Returns false on BMG / non-14.00 or invalid port.
inline bool portInfo(bool isDgpu, uint32_t gmd, int port, PortInfo *out) {
	if (!out || !isMtlDisplay14_00(isDgpu, gmd) || !isValidMtlPort(port)) return false;
	static const char *const kNames[7] = { "A", "B", "", "TC1", "TC2", "TC3", "TC4" };
	PortInfo p = {};
	p.port   = port;
	p.ddiSel = (uint32_t)port + 1u;
	p.name   = kNames[port];
	if (port == kPortA || port == kPortB) {
		p.phy      = port; // PHY_A = 0, PHY_B = 1
		p.phyKind  = PhyKind::kC10;
		p.isTc     = false;
		p.tcPort   = -1;
		p.fia      = -1;
		p.fiaIdx   = -1;
		p.aux      = port == kPortA ? 0x64010u : 0x64110u;
		p.gmbusPin = port == kPortA ? 1u : 2u; // GMBUS_PIN_1_BXT / GMBUS_PIN_2_BXT
	} else {
		const int tc = port - kPortTc1; // 0..3
		p.phy        = 5 + tc;          // PHY_F..PHY_I (5..8)
		p.phyKind    = PhyKind::kC20;
		p.isTc       = true;
		p.tcPort     = tc;
		p.fia        = tc / 2;          // TC1,TC2 -> FIA0; TC3,TC4 -> FIA1
		p.fiaIdx     = tc % 2;          // 0 or 1 within modular FIA
		p.aux        = 0x16F210u + (uint32_t)tc * 0x200u;
		p.gmbusPin   = (uint8_t)(9 + tc); // GMBUS_PIN_9_TC1_ICP .. GMBUS_PIN_12_TC4_ICP
	}
	p.clkSel = (uint32_t)(p.phy + 1) << 28;
	*out = p;
	return true;
}

// ---- FIA & XELPDP Type-C Register Map (intel_tc_phy_regs.h, intel_cx0_phy_regs.h) ----------------------------------
constexpr uint32_t kFia0Base = 0x163000u; // Linux FIA1_BASE (TC1, TC2)
constexpr uint32_t kFia1Base = 0x16E000u; // Linux FIA2_BASE (TC3, TC4)

constexpr uint32_t fiaBase(int fia) {
	return fia == 0 ? kFia0Base : (fia == 1 ? kFia1Base : 0u);
}

// FIA relative offsets
constexpr uint32_t kFiaOffDflexPa1    = 0x00880u; // PORT_TX_DFLEXPA1 (Pin Assignment)
constexpr uint32_t kFiaOffDflexDppms  = 0x00890u; // PORT_TX_DFLEXDPPMS (PHY Mode Status Completed)
constexpr uint32_t kFiaOffDflexDpcsss = 0x00894u; // PORT_TX_DFLEXDPCSSS (Safe Mode / NOT_SAFE control)
constexpr uint32_t kFiaOffDflexDpsp   = 0x008A0u; // PORT_TX_DFLEXDPSP (Live Status / Modular FIA)

constexpr uint32_t portTxDflexPa1(int fia)    { const uint32_t b = fiaBase(fia); return b ? b + kFiaOffDflexPa1 : 0u; }
constexpr uint32_t portTxDflexDppms(int fia)  { const uint32_t b = fiaBase(fia); return b ? b + kFiaOffDflexDppms : 0u; }
constexpr uint32_t portTxDflexDpcsss(int fia) { const uint32_t b = fiaBase(fia); return b ? b + kFiaOffDflexDpcsss : 0u; }
constexpr uint32_t portTxDflexDpsp(int fia)   { const uint32_t b = fiaBase(fia); return b ? b + kFiaOffDflexDpsp : 0u; }

// XELPDP PORT_BUF_CTL1 for TC1..TC4 (Display 14.00)
constexpr uint32_t tcPortBufCtl1(int tcPort) {
	return (tcPort >= 0 && tcPort <= 3) ? (0x16F200u + (uint32_t)tcPort * 0x200u) : 0u;
}
// TCSS_DDI_STATUS for TC1..TC4 (intel_display_regs.h / adlp_tc_phy_is_ready): 0x161500 + tcPort * 4, bit 2 = READY.
constexpr uint32_t tcssDdiStatusReg(int tcPort) {
	return (tcPort >= 0 && tcPort <= 3) ? (0x161500u + (uint32_t)tcPort * 4u) : 0u;
}
constexpr uint32_t kTcssDdiStatusReady = 1u << 2; // TCSS_DDI_STATUS_READY

// PORT_BUF_CTL1 bits (intel_cx0_phy_regs.h)
constexpr uint32_t kPortBufD2dLinkState  = 1u << 28; // XELPDP_PORT_BUF_D2D_LINK_STATE
constexpr uint32_t kPortBufSocPhyReady   = 1u << 24; // XELPDP_PORT_BUF_SOC_PHY_READY
constexpr uint32_t kPortBufReversal      = 1u << 16; // XELPDP_PORT_REVERSAL
constexpr uint32_t kPortBufIoSelectTbt   = 1u << 11; // XELPDP_PORT_BUF_IO_SELECT_TBT
constexpr uint32_t kPortBufPhyIdle       = 1u << 7;  // XELPDP_PORT_BUF_PHY_IDLE
constexpr uint32_t kPortBufTcOwnership   = 1u << 6;  // XELPDP_TC_PHY_OWNERSHIP
constexpr uint32_t kPortBufTcssPowerReq  = 1u << 5;  // XELPDP_TCSS_POWER_REQUEST
constexpr uint32_t kPortBufTcssPowerState= 1u << 4;  // XELPDP_TCSS_POWER_STATE

// South Display / PICA / DDI / Transcoder read-only diagnostic registers (intel_display_regs.h)
constexpr uint32_t kSouthChicken1    = 0xC2000u; // SOUTH_CHICKEN1 (HPD inversion)
constexpr uint32_t kSdeIsr           = 0xC4000u; // SDEISR (live legacy/DDI HPD status)
constexpr uint32_t kShotplugCtlDdi   = 0xC4030u; // SHOTPLUG_CTL_DDI
constexpr uint32_t kShotplugCtlTc    = 0xC4034u; // SHOTPLUG_CTL_TC
constexpr uint32_t kPicaInterruptIsr = 0x16FE50u;// PICAINTERRUPT_ISR (MTL DP-Alt/TBT live HPD)

constexpr uint32_t ddiBufCtlReg(int port) {
	return isValidMtlPort(port) ? (0x64000u + (uint32_t)port * 0x100u) : 0u;
}
constexpr uint32_t transDdiFuncCtlReg(int pipe) {
	return (pipe >= 0 && pipe <= 3) ? (0x60400u + (uint32_t)pipe * 0x1000u) : 0u;
}
constexpr uint32_t sdeDdiLiveBit(int port) {
	return port == kPortA ? (1u << 16) : (port == kPortB ? (1u << 17) : 0u);
}
constexpr uint32_t sdeTcLiveBit(int tcPort) {
	return (tcPort >= 0 && tcPort <= 3) ? (1u << (24u + (uint32_t)tcPort)) : 0u;
}
// XELPDP PICAINTERRUPT_ISR bits (intel_display_regs.h):
//   XELPDP_DP_ALT_HOTPLUG(tc): bit 16 + tc (bits 19:16 for TC1..TC4)
//   XELPDP_TBT_HOTPLUG(tc):    bit tc      (bits 3:0 for TC1..TC4)
constexpr uint32_t picaDpAltLiveBit(int tcPort) {
	return (tcPort >= 0 && tcPort <= 3) ? (1u << (16u + (uint32_t)tcPort)) : 0u;
}
constexpr uint32_t picaTbtLiveBit(int tcPort) {
	return (tcPort >= 0 && tcPort <= 3) ? (1u << (uint32_t)tcPort) : 0u;
}

// DFLEXDPPMS / DFLEXDPCSSS bit positions (per modular FIA index 0..1)
constexpr uint32_t dpPhyModeStatusCompletedBit(int fiaIdx) {
	return (fiaIdx >= 0 && fiaIdx <= 1) ? (1u << (uint32_t)fiaIdx) : 0u;
}
constexpr uint32_t dpPhyModeStatusNotSafeBit(int fiaIdx) {
	return (fiaIdx >= 0 && fiaIdx <= 1) ? (1u << (uint32_t)fiaIdx) : 0u;
}

// DFLEXDPSP bit positions
constexpr uint32_t kDflexDpspModularFia = 1u << 4;
constexpr uint32_t tcLiveStateTcBit(int fiaIdx) {
	return (fiaIdx >= 0 && fiaIdx <= 1) ? (1u << ((uint32_t)fiaIdx * 8u + 5u)) : 0u;
}
constexpr uint32_t tcLiveStateTbtBit(int fiaIdx) {
	return (fiaIdx >= 0 && fiaIdx <= 1) ? (1u << ((uint32_t)fiaIdx * 8u + 6u)) : 0u;
}
constexpr uint32_t kFiaInvalidRead = 0xFFFFFFFFu; // TCCOLD / unpowered FIA reads all-ones

// DP_LANE_ASSIGNMENT_MASK(fiaIdx): bits [3:0] for fiaIdx 0, bits [11:8] for fiaIdx 1 (intel_tc.c get_lane_mask).
// On MTL MateBook 14 2024 TC2 (FIA0.1): empty=0x0, Pin D normal=0x3 (lanes 0..1), Pin D reversed=0xC (lanes 2..3),
// Pin C/E 4-lane=0xF (lanes 0..3).
constexpr uint8_t dpLaneAssignmentMask(uint32_t dflexDpsp, int fiaIdx) {
	if (fiaIdx < 0 || fiaIdx > 1 || dflexDpsp == kFiaInvalidRead) return 0u;
	return (uint8_t)((dflexDpsp >> ((uint32_t)fiaIdx * 8u)) & 0xFu);
}

// Map FIA DP lane assignment mask to CX0 PHY owned lane mask (Linux intel_cx0_phy.c intel_cx0_get_owned_lane_mask):
//   In DP-Alt Pin D/F (2 DP lanes + USB3), the hardware TCSS mux routes the active DP pair onto CX0 PHY lane 0
//   regardless of cable orientation (0x3 normal OR 0xC flipped), while CX0 PHY lane 1 is owned by USB 3.2!
//   0x3 or 0xC (2 DP lanes) -> 0x1 (INTEL_CX0_LANE0 only; NEVER touch lane 1)
//   0xF        (4 DP lanes) -> 0x3 (INTEL_CX0_BOTH_LANES)
constexpr uint8_t ownedCx0LaneMask(uint8_t dpLaneMask) {
	switch (dpLaneMask) {
	case 0x3u:
	case 0xCu: return 0x1u;
	case 0xFu: return 0x3u;
	default:   return 0u;
	}
}

// Diagnostic indicator only: physical Type-C plug orientation from DFLEXDPSP (0xC = flipped).
// NEVER passed to CX0 PHY/DDI lane reversal in DP-Alt mode (HW TCSS mux handles cable flip automatically).
constexpr bool isCableFlippedFromDpsp(uint8_t dpLaneMask) {
	return dpLaneMask == 0xCu;
}

// ---- Live Status & Pin Assignment decoding -------------------------------------------------------------------------
enum LiveStatusBit : uint8_t {
	kLiveNone   = 0,
	kLiveTbtAlt = 1u << 0, // lowest priority among active modes
	kLiveDpAlt  = 1u << 1, // preferred over TBT-Alt
	kLiveLegacy = 1u << 2, // highest priority (fixed connector / legacy HPD)
};

// Decode FIA DFLEXDPSP live bits + optional PCH/PICA legacy HPD live flag.
// Returns kLiveNone when FIA is inaccessible (0xFFFFFFFF / TCCOLD) or fiaIdx invalid.
constexpr uint8_t decodeLiveStatus(uint32_t dflexDpsp, int fiaIdx, bool legacyHpdLive) {
	if (fiaIdx < 0 || fiaIdx > 1) return kLiveNone;
	uint8_t mask = kLiveNone;
	if (legacyHpdLive) mask |= kLiveLegacy;
	if (dflexDpsp == kFiaInvalidRead) return mask;
	if (dflexDpsp & tcLiveStateTcBit(fiaIdx))  mask |= kLiveDpAlt;
	if (dflexDpsp & tcLiveStateTbtBit(fiaIdx)) mask |= kLiveTbtAlt;
	return mask;
}

// Display 14.00 (xelpdp_tc_phy_hpd_live_status): live HPD comes from PICAINTERRUPT_ISR
// (DP-Alt bits 19:16, TBT-Alt bits 3:0) and SDEISR (Legacy TC bits 27:24), remaining
// observable even while FIA is in TCCOLD (0xFFFFFFFF).
constexpr uint8_t decodePicaLiveStatus(uint32_t picaIsr, uint32_t sdeIsr, int tcPort) {
	if (tcPort < 0 || tcPort > 3) return kLiveNone;
	uint8_t mask = kLiveNone;
	if (picaIsr != kFiaInvalidRead) {
		if (picaIsr & picaDpAltLiveBit(tcPort)) mask |= kLiveDpAlt;
		if (picaIsr & picaTbtLiveBit(tcPort))   mask |= kLiveTbtAlt;
	}
	if (sdeIsr != kFiaInvalidRead && (sdeIsr & sdeTcLiveBit(tcPort)))
		mask |= kLiveLegacy;
	return mask;
}

// Combine Display 14.00 PICA/SDE live bits with FIA DFLEXDPSP live bits for read-only topology diagnosis.
constexpr uint8_t decodeMtlLiveStatus(uint32_t picaIsr, uint32_t sdeIsr, uint32_t dflexDpsp, int tcPort, int fiaIdx) {
	const uint8_t picaMask = decodePicaLiveStatus(picaIsr, sdeIsr, tcPort);
	const uint8_t fiaMask = decodeLiveStatus(dflexDpsp, fiaIdx, (picaMask & kLiveLegacy) != 0);
	return (uint8_t)(picaMask | fiaMask);
}

// VESA DP Alt Mode Pin Assignments in PORT_TX_DFLEXPA1 (4-bit field per fiaIdx)
enum class PinAssignment : uint8_t {
	kNone = 0x0,
	kA    = 0x1, // deprecated
	kB    = 0x2, // deprecated
	kC    = 0x3, // 4 DP lanes
	kD    = 0x4, // 2 DP lanes + USB3
	kE    = 0x5, // 4 DP lanes (DP-to-Type-C)
	kF    = 0x6, // 2 DP lanes (DP-to-Type-C)
};

constexpr PinAssignment decodePinAssignment(uint32_t dflexPa1, int fiaIdx) {
	if (fiaIdx < 0 || fiaIdx > 1 || dflexPa1 == kFiaInvalidRead) return PinAssignment::kNone;
	const uint32_t v = (dflexPa1 >> ((uint32_t)fiaIdx * 4u)) & 0xFu;
	if (v > 0x6u) return PinAssignment::kNone;
	return static_cast<PinAssignment>(v);
}

constexpr uint8_t maxLanesForPin(PinAssignment pin) {
	switch (pin) {
	case PinAssignment::kC:
	case PinAssignment::kE: return 4u;
	case PinAssignment::kD:
	case PinAssignment::kF: return 2u;
	default:                return 0u;
	}
}

constexpr bool isValidDpAltPin(PinAssignment pin) {
	return maxLanesForPin(pin) != 0u;
}

// Linux intel_cx0_phy.c intel_cx0_get_owned_lane_mask:
//   DP-Alt Pin C/E (maxLanes == 4) -> INTEL_CX0_BOTH_LANES (0x3)
//   DP-Alt Pin D/F (maxLanes == 2) -> INTEL_CX0_LANE0 (0x1; lane 1 belongs to USB 3.2)
constexpr uint8_t ownedCx0LaneMaskForPin(PinAssignment pin) {
	const uint8_t lanes = maxLanesForPin(pin);
	if (lanes > 2u) return 0x3u;
	if (lanes > 0u) return 0x1u;
	return 0u;
}

struct LaneConfig {
	uint8_t laneMask = 0; // bitmask of physical TX lanes (bits 0..3)
	uint8_t maxLanes = 0; // 0, 2, or 4
	bool reversed    = false;
	bool valid       = false;
};

// Effective lane mask and maximum lane count for a Pin Assignment (C/D/E/F) and cable reversal.
//   Pin C, E: 4 lanes -> mask 0xF (lanes 0..3) regardless of reversal (PORT_BUF_CTL1 bit 16 handles order).
//   Pin D, F: 2 lanes -> normal mask 0x3 (lanes 0..1), reversed mask 0xC (lanes 2..3).
constexpr LaneConfig laneConfigForPin(PinAssignment pin, bool laneReversal) {
	switch (pin) {
	case PinAssignment::kC:
	case PinAssignment::kE:
		return { 0xFu, 4u, laneReversal, true };
	case PinAssignment::kD:
	case PinAssignment::kF:
		return { laneReversal ? (uint8_t)0xCu : (uint8_t)0x3u, 2u, laneReversal, true };
	default:
		return { 0u, 0u, laneReversal, false };
	}
}

// Compute physical lane mask for any active TC mode (Legacy / DP-Alt / TBT-Alt).
enum class TcMode : uint8_t {
	kDisconnected = 0,
	kTbtAlt       = 1,
	kDpAlt        = 2,
	kLegacy       = 3,
};

constexpr LaneConfig laneConfigForMode(TcMode mode, PinAssignment pin, bool laneReversal) {
	switch (mode) {
	case TcMode::kLegacy:
		return { 0xFu, 4u, laneReversal, true };
	case TcMode::kDpAlt:
		return laneConfigForPin(pin, laneReversal);
	case TcMode::kTbtAlt:
		// TBT tunnel does not directly own FIA DP lanes; virtual DP link supports up to 4 lanes.
		return { 0u, 4u, false, true };
	default:
		return { 0u, 0u, false, false };
	}
}

constexpr const char *tcModeName(TcMode mode, bool fiaCold) {
	if (fiaCold && mode == TcMode::kDisconnected) return "tccold";
	switch (mode) {
	case TcMode::kLegacy: return "legacy";
	case TcMode::kDpAlt:  return "dp-alt";
	case TcMode::kTbtAlt: return "tbt-alt";
	default:              return "disconnected";
	}
}

constexpr const char *pinAssignmentName(PinAssignment pin) {
	switch (pin) {
	case PinAssignment::kA: return "A";
	case PinAssignment::kB: return "B";
	case PinAssignment::kC: return "C";
	case PinAssignment::kD: return "D";
	case PinAssignment::kE: return "E";
	case PinAssignment::kF: return "F";
	default:                return "none";
	}
}

// Read-only diagnostic summary for a single MTL TC port (TC1..TC4), used by debug.intelxefb_tc_diag.
struct TcDiagPort {
	int           tcPort        = -1;
	int           fia           = -1;
	int           fiaIdx        = -1;
	bool          fiaCold       = false;
	uint8_t       liveMask      = 0;
	uint8_t       fiaLiveMask   = 0;
	uint8_t       picaLiveMask  = 0;
	bool          picaDpAltLive = false;
	bool          picaTbtLive   = false;
	bool          sdeLegacyLive = false;
	TcMode        mode          = TcMode::kDisconnected;
	PinAssignment pin           = PinAssignment::kNone;
	uint8_t       dpLaneMask    = 0;
	uint8_t       ownedLaneMask = 0;
	LaneConfig    lanes         = {};
	bool          reversal      = false; // PHY/DDI reversal (ALWAYS false in DP-Alt; HW TCSS mux handles cable flip)
	bool          cableFlipped  = false; // Diagnostic plug orientation (DFLEXDPSP == 0xC)
	bool          phyOwned      = false;
	bool          tbtIo         = false;
	bool          tcssPowered   = false;
	bool          phyReady      = false;
	bool          notSafe       = false;
	bool          ddiEnabled    = false;
};

inline TcDiagPort decodeTcDiagPort(int tcPort, uint32_t picaIsr, uint32_t sdeIsr,
                                   uint32_t dflexDpsp, uint32_t dflexDppms,
                                   uint32_t dflexDpcsss, uint32_t dflexPa1,
                                   uint32_t portBufCtl1, uint32_t ddiBufCtl,
                                   uint32_t tcssDdiStatus = 0u) {
	TcDiagPort d = {};
	if (tcPort < 0 || tcPort > 3) return d;
	d.tcPort        = tcPort;
	d.fia           = tcPort / 2;
	d.fiaIdx        = tcPort % 2;
	d.fiaCold       = (dflexDpsp == kFiaInvalidRead);
	d.picaDpAltLive = (picaIsr != kFiaInvalidRead) && ((picaIsr & picaDpAltLiveBit(tcPort)) != 0u);
	d.picaTbtLive   = (picaIsr != kFiaInvalidRead) && ((picaIsr & picaTbtLiveBit(tcPort)) != 0u);
	d.sdeLegacyLive = (sdeIsr  != kFiaInvalidRead) && ((sdeIsr  & sdeTcLiveBit(tcPort)) != 0u);
	d.picaLiveMask  = decodePicaLiveStatus(picaIsr, sdeIsr, tcPort);
	d.fiaLiveMask   = decodeLiveStatus(dflexDpsp, d.fiaIdx, d.sdeLegacyLive);
	d.liveMask      = (uint8_t)(d.picaLiveMask | d.fiaLiveMask);
	d.pin           = decodePinAssignment(dflexPa1, d.fiaIdx);
	d.dpLaneMask    = dpLaneAssignmentMask(dflexDpsp, d.fiaIdx);

	// Display 14.00 mode decoding:
	// SDEISR TC bits can float high on non-legacy Type-C ports (observed on MateBook 14 2024 TC2: sde_isr bit 25).
	// PICA DP-Alt HPD or an active FIA Pin Assignment (C..F) with non-zero DP lane assignment MUST win over SDEISR.
	const bool fiaDpAltHint = isValidDpAltPin(d.pin) && d.dpLaneMask != 0u;
	if (d.picaDpAltLive || fiaDpAltHint || (!d.fiaCold && (d.fiaLiveMask & kLiveDpAlt))) {
		d.mode = TcMode::kDpAlt;
	} else if (d.picaTbtLive || (!d.fiaCold && (d.fiaLiveMask & kLiveTbtAlt))) {
		d.mode = TcMode::kTbtAlt;
	} else if (!d.picaDpAltLive && !d.picaTbtLive && d.pin == PinAssignment::kNone &&
	           d.dpLaneMask == 0u && d.sdeLegacyLive) {
		d.mode = TcMode::kLegacy;
	} else {
		d.mode = TcMode::kDisconnected;
	}

	const bool bufValid    = (portBufCtl1 != kFiaInvalidRead);
	const bool bufReversal = bufValid && ((portBufCtl1 & kPortBufReversal) != 0u);
	// Linux intel_cx0_phy.c: lane reversal is NEVER used in DP-Alt mode (HW TCSS mux handles cable flip).
	d.cableFlipped = (d.mode == TcMode::kDpAlt) && isCableFlippedFromDpsp(d.dpLaneMask);
	d.reversal     = (d.mode == TcMode::kDpAlt) ? false : bufReversal;
	d.phyOwned     = bufValid && ((portBufCtl1 & kPortBufTcOwnership) != 0u);
	d.tbtIo        = bufValid && ((portBufCtl1 & kPortBufIoSelectTbt) != 0u);
	d.tcssPowered  = bufValid && ((portBufCtl1 & kPortBufTcssPowerState) != 0u);
	d.phyReady     = (tcssDdiStatus != kFiaInvalidRead && (tcssDdiStatus & kTcssDdiStatusReady) != 0u) ||
	                 (dflexDppms != kFiaInvalidRead && (dflexDppms & dpPhyModeStatusCompletedBit(d.fiaIdx)) != 0u) ||
	                 (bufValid && (portBufCtl1 & kPortBufSocPhyReady) != 0u);
	d.notSafe      = (dflexDpcsss != kFiaInvalidRead) && ((dflexDpcsss & dpPhyModeStatusNotSafeBit(d.fiaIdx)) != 0u);
	d.ddiEnabled   = (ddiBufCtl != kFiaInvalidRead) && ((ddiBufCtl & (1u << 31)) != 0u);
	d.lanes        = laneConfigForMode(d.mode, d.pin, d.mode == TcMode::kDpAlt ? d.cableFlipped : d.reversal);
	if (d.mode == TcMode::kDpAlt) {
		d.ownedLaneMask = isValidDpAltPin(d.pin) ? ownedCx0LaneMaskForPin(d.pin) : ownedCx0LaneMask(d.dpLaneMask);
	} else if (d.mode == TcMode::kLegacy) {
		d.ownedLaneMask = 0x3u;
	} else {
		d.ownedLaneMask = 0u;
	}
	return d;
}

// ---- Live TCSS / FIA DP-Alt PHY connect & disconnect (Linux intel_tc.c xelpdp_tc_phy_ops) --------------------------
struct TcConnectResult {
	bool          ok             = false;
	int           tcPort         = -1;
	int           fia            = -1;
	int           fiaIdx         = -1;
	PinAssignment pin            = PinAssignment::kNone;
	uint8_t       dpLaneMask     = 0;
	uint8_t       ownedLaneMask  = 0;     // 0x1 (Pin D/F, INTEL_CX0_LANE0 only) or 0x3 (Pin C/E, both)
	uint8_t       maxLanes       = 0;     // 2 or 4
	bool          reversed       = false; // ALWAYS false in DP-Alt (HW TCSS mux handles cable orientation)
	bool          cableFlipped   = false; // Diagnostic plug flip from DFLEXDPSP (0xC)
	bool          tcssPowered    = false;
	bool          phyOwned       = false;
	bool          ddiStatusReady = false;
	const char   *failReason     = "none";
};

// Linux xelpdp_tc_phy_disconnect (intel_tc.c:1235-1248):
//   1. Clear TC_PHY_OWNERSHIP & IO_SELECT_TBT (xelpdp_tc_phy_take_ownership(false))
//   2. Clear TCSS_POWER_REQUEST (__xelpdp_tc_phy_enable_tcss_power(false))
//   3. Poll TCSS_POWER_STATE == 0 (<= 5 ms, xelpdp_tc_phy_wait_for_tcss_power(false))
// Display 14.00 does NOT touch legacy ICL/TGL DFLEXDPCSSS.
template <typename RdFn, typename WrFn, typename DelayFn>
inline void tcPhyDisconnect(int tcPort, RdFn rd, WrFn wr, DelayFn delayUs) {
	if (tcPort < 0 || tcPort > 3) return;
	const uint32_t pbReg = tcPortBufCtl1(tcPort);
	const uint32_t pb    = rd(pbReg);
	if (pb == kFiaInvalidRead) return;
	const uint32_t unowned = pb & ~(kPortBufTcOwnership | kPortBufIoSelectTbt);
	wr(pbReg, unowned);
	wr(pbReg, unowned & ~kPortBufTcssPowerReq);

	constexpr uint32_t kStepUs = 100u;
	constexpr uint32_t kMaxSteps = 50u; // 5 ms ceiling (Linux xelpdp_tc_phy_wait_for_tcss_power)
	for (uint32_t step = 0; step <= kMaxSteps; ++step) {
		const uint32_t v = rd(pbReg);
		if (v == kFiaInvalidRead || (v & kPortBufTcssPowerState) == 0u) break;
		if (step < kMaxSteps) delayUs(kStepUs);
	}
}

// Linux xelpdp_tc_phy_connect (intel_tc.c:1203-1233 + adlp_tc_phy_is_ready:850-867):
//   Pre-flight: PICAINTERRUPT_ISR DP-Alt live bit only (does NOT reject TCCOLD FIA before powering TCSS!).
//   (a) PORT_BUF_CTL1 |= TCSS_POWER_REQUEST
//   (b) Poll TCSS_DDI_STATUS(tcPort) & TCSS_DDI_STATUS_READY (bit 2, <= 500 ms; tolerates 0xFFFFFFFF during TCCOLD wake)
//   (c) Poll PORT_BUF_CTL1 & TCSS_POWER_STATE (<= 5 ms)
//   (d) PORT_BUF_CTL1 clear IO_SELECT_TBT, set TC_PHY_OWNERSHIP
//   (e) Re-read PICAINTERRUPT_ISR & DFLEXPA1 to verify DP-Alt live and valid Pin C/D/E/F;
//       ownedLaneMask = ownedCx0LaneMaskForPin(pin) (Pin D/F -> 0x1 LANE0 only), reversed = false.
//   Display 14.00 does NOT touch DFLEXDPPMS, DFLEXDPCSSS, or pre-poll SOC_PHY_READY (waited in laneReset()).
//   Any step failure automatically rolls back via tcPhyDisconnect().
template <typename RdFn, typename WrFn, typename DelayFn>
inline bool tcPhyConnect(int tcPort, RdFn rd, WrFn wr, DelayFn delayUs, TcConnectResult *out) {
	TcConnectResult res = {};
	res.tcPort = tcPort;
	auto fail = [&](const char *reason, bool rollback) -> bool {
		if (rollback) tcPhyDisconnect(tcPort, rd, wr, delayUs);
		res.ok         = false;
		res.failReason = reason;
		if (out) *out = res;
		return false;
	};

	if (tcPort < 0 || tcPort > 3) return fail("invalid-tc-port", false);
	const int fia    = tcPort / 2;
	const int fiaIdx = tcPort % 2;
	res.fia          = fia;
	res.fiaIdx       = fiaIdx;

	// Pre-flight check: PICAINTERRUPT_ISR DP-Alt live bit (observable even when FIA is in TCCOLD).
	const uint32_t pica0 = rd(kPicaInterruptIsr);
	if (pica0 == kFiaInvalidRead) return fail("pica-invalid", false);
	if ((pica0 & picaDpAltLiveBit(tcPort)) == 0u) {
		return fail((pica0 & picaTbtLiveBit(tcPort)) ? "tbt-alt-unsupported" : "no-dp-alt-hpd", false);
	}

	const uint32_t pbReg    = tcPortBufCtl1(tcPort);
	const uint32_t ddiStReg = tcssDdiStatusReg(tcPort);
	const uint32_t pa1Reg   = portTxDflexPa1(fia);
	const uint32_t dpspReg  = portTxDflexDpsp(fia);

	// (a) Request TCSS power (wakes TCSS/FIA out of TCCOLD).
	const uint32_t pb0 = rd(pbReg);
	if (pb0 == kFiaInvalidRead) return fail("buf-ctl1-invalid", false);
	wr(pbReg, pb0 | kPortBufTcssPowerReq);

	// (b) Wait for TCSS_DDI_STATUS_READY (<= 500 ms, Linux tc_phy_wait_for_ready -> adlp_tc_phy_is_ready).
	// Fast-poll at 100 us for the first 2 ms, then 1 ms steps up to 500 ms so callers can sleep instead of busy-spinning.
	bool ddiReady = false;
	for (uint32_t waitedUs = 0; ; ) {
		const uint32_t st = rd(ddiStReg);
		if (st != kFiaInvalidRead && (st & kTcssDdiStatusReady) != 0u) { ddiReady = true; break; }
		if (waitedUs >= 500000u) break;
		const uint32_t stepUs = waitedUs < 2000u ? 100u : 1000u;
		delayUs(stepUs);
		waitedUs += stepUs;
	}
	if (!ddiReady) return fail("tcss-ddi-ready-timeout", true);

	// (c) Wait for TCSS_POWER_STATE (<= 5 ms, Linux xelpdp_tc_phy_wait_for_tcss_power).
	constexpr uint32_t kStepUs = 100u;
	constexpr uint32_t kPwrMaxSteps = 50u; // 5 ms
	bool powered = false;
	for (uint32_t step = 0; step <= kPwrMaxSteps; ++step) {
		const uint32_t v = rd(pbReg);
		if (v == kFiaInvalidRead) return fail("tcss-power-invalid", true);
		if ((v & kPortBufTcssPowerState) != 0u) { powered = true; break; }
		if (step < kPwrMaxSteps) delayUs(kStepUs);
	}
	if (!powered) return fail("tcss-power-timeout", true);

	// (d) Clear IO_SELECT_TBT and assert TC_PHY_OWNERSHIP.
	const uint32_t pbOwn = rd(pbReg);
	if (pbOwn == kFiaInvalidRead) return fail("buf-ctl1-lost", true);
	wr(pbReg, (pbOwn & ~kPortBufIoSelectTbt) | kPortBufTcOwnership);

	// (e) Re-read PICA & FIA DFLEXPA1 after ownership to verify DP-Alt live and Pin C/D/E/F.
	const uint32_t pica1 = rd(kPicaInterruptIsr);
	const uint32_t pa1   = rd(pa1Reg);
	const uint32_t dpsp  = rd(dpspReg);
	const uint32_t pb1   = rd(pbReg);
	const uint32_t ddiSt = rd(ddiStReg);
	if (pica1 == kFiaInvalidRead || (pica1 & picaDpAltLiveBit(tcPort)) == 0u) {
		return fail("dp-alt-hpd-lost", true);
	}
	if (pa1 == kFiaInvalidRead || pb1 == kFiaInvalidRead) {
		return fail("fia-pa1-invalid", true);
	}
	const PinAssignment pin = decodePinAssignment(pa1, fiaIdx);
	const uint8_t maxLanes  = maxLanesForPin(pin);
	const uint8_t owned     = ownedCx0LaneMaskForPin(pin);
	if (!isValidDpAltPin(pin) || maxLanes == 0u || owned == 0u) {
		return fail("invalid-pin", true);
	}

	res.ok             = true;
	res.pin            = pin;
	res.dpLaneMask     = dpLaneAssignmentMask(dpsp, fiaIdx);
	res.ownedLaneMask  = owned;
	res.maxLanes       = maxLanes;
	res.reversed       = false; // NEVER use PHY/DDI lane reversal in DP-Alt mode
	res.cableFlipped   = isCableFlippedFromDpsp(res.dpLaneMask);
	res.tcssPowered    = (pb1 & kPortBufTcssPowerState) != 0u;
	res.phyOwned       = (pb1 & kPortBufTcOwnership) != 0u;
	res.ddiStatusReady = (ddiSt != kFiaInvalidRead) && ((ddiSt & kTcssDdiStatusReady) != 0u);
	res.failReason     = "ok";
	if (out) *out = res;
	return true;
}

// ---- Target mode priority & Safe Mode / Ownership state machine (intel_tc.c) ---------------------------------------
// Mode priority matches Linux intel_tc.c (fls(live_status_mask)): Legacy > DP-Alt > TBT-Alt.
constexpr TcMode selectTargetMode(uint8_t liveMask, bool isLegacyPort) {
	if (isLegacyPort) {
		return (liveMask & kLiveLegacy) ? TcMode::kLegacy : TcMode::kDisconnected;
	}
	if (liveMask & kLiveLegacy) return TcMode::kLegacy;
	if (liveMask & kLiveDpAlt)  return TcMode::kDpAlt;
	if (liveMask & kLiveTbtAlt) return TcMode::kTbtAlt;
	return TcMode::kDisconnected;
}

enum class HandshakeStatus : uint8_t {
	kOk = 0,
	kUnsupportedPlatform, // BMG dGPU or non-14.00 GMD
	kNotTcPort,           // DDI A / DDI B / invalid port
	kBusyActiveLink,      // Pipe still driving port; defer mode switch
	kFiaInaccessible,     // TCCOLD / 0xFFFFFFFF read
	kPhyNotReady,         // DFLEXDPPMS COMPLETED bit not set
	kLiveLostAfterOwn,    // HPD dropped after taking ownership (rolled back to safe mode)
	kInvalidPinAssign,    // DP-Alt has no valid Pin C/D/E/F (rolled back to safe mode)
};

// Pure-value register snapshot & command plan for one TC port handshake.
struct TcHwSnapshot {
	uint32_t dflexDpsp   = 0;
	uint32_t dflexDppms  = 0;
	uint32_t dflexDpcsss = 0;
	uint32_t dflexPa1    = 0;
	uint32_t portBufCtl1 = 0;
	bool legacyHpdLive   = false;
	bool laneReversal    = false;
};

struct TcState {
	int port          = -1;
	int tcPort        = -1;
	int fia           = -1;
	int fiaIdx        = -1;
	bool isLegacyPort = false;
	TcMode mode       = TcMode::kDisconnected;
	bool phyOwned     = false; // PORT_BUF_CTL1 bit 6
	bool safeMode     = true;  // true => DFLEXDPCSSS NOT_SAFE bit cleared (safe for USB/IOM)
	LaneConfig lanes  = {};
	uint32_t activeLinks = 0;
};

// Transition output: records the exact register updates the caller must apply (in order).
struct TcTransition {
	HandshakeStatus status = HandshakeStatus::kOk;
	TcMode prevMode        = TcMode::kDisconnected;
	TcMode nextMode        = TcMode::kDisconnected;
	bool writeDpcsss       = false;
	uint32_t dpcsssReg     = 0;
	uint32_t dpcsssVal     = 0;
	bool writePortBufCtl1  = false;
	uint32_t portBufReg    = 0;
	uint32_t portBufVal    = 0;
	bool rolledBack        = false;
};

inline bool initTcState(bool isDgpu, uint32_t gmd, int port, bool isLegacyPort, TcState *st) {
	PortInfo pi = {};
	if (!st || !portInfo(isDgpu, gmd, port, &pi) || !pi.isTc) return false;
	*st              = {};
	st->port         = pi.port;
	st->tcPort       = pi.tcPort;
	st->fia          = pi.fia;
	st->fiaIdx       = pi.fiaIdx;
	st->isLegacyPort = isLegacyPort;
	st->mode         = TcMode::kDisconnected;
	st->phyOwned     = false;
	st->safeMode     = true;
	st->activeLinks  = 0;
	return true;
}

// Compute the safe-mode / ownership release transition back to Disconnected.
inline TcTransition disconnectTc(bool isDgpu, uint32_t gmd, TcState &st, const TcHwSnapshot &hw) {
	TcTransition tr = {};
	tr.prevMode = st.mode;
	tr.nextMode = st.mode;
	if (!isMtlDisplay14_00(isDgpu, gmd)) {
		tr.status = HandshakeStatus::kUnsupportedPlatform;
		return tr;
	}
	if (!isMtlTcPort(st.port) || st.fia < 0 || st.fiaIdx < 0) {
		tr.status = HandshakeStatus::kNotTcPort;
		return tr;
	}
	if (st.activeLinks > 0) {
		tr.status = HandshakeStatus::kBusyActiveLink;
		return tr;
	}
	const uint32_t notSafeBit = dpPhyModeStatusNotSafeBit(st.fiaIdx);
	tr.dpcsssReg        = portTxDflexDpcsss(st.fia);
	tr.dpcsssVal        = (hw.dflexDpcsss == kFiaInvalidRead ? 0u : hw.dflexDpcsss) & ~notSafeBit;
	tr.writeDpcsss      = (hw.dflexDpcsss != kFiaInvalidRead) && ((hw.dflexDpcsss & notSafeBit) != 0 || !st.safeMode);
	tr.portBufReg       = tcPortBufCtl1(st.tcPort);
	tr.portBufVal       = hw.portBufCtl1 & ~(kPortBufTcOwnership | kPortBufIoSelectTbt);
	tr.writePortBufCtl1 = ((hw.portBufCtl1 & (kPortBufTcOwnership | kPortBufIoSelectTbt)) != 0) || st.phyOwned;

	st.mode     = TcMode::kDisconnected;
	st.phyOwned = false;
	st.safeMode = true;
	st.lanes    = {};
	tr.nextMode = TcMode::kDisconnected;
	tr.status   = HandshakeStatus::kOk;
	return tr;
}

// Evaluate live status + FIA readiness and plan/apply Safe Mode & Ownership transition.
// `recheckDpsp` models the post-ownership re-read of DFLEXDPSP (detecting cable yank during handshake).
inline TcTransition updateTcMode(bool isDgpu, uint32_t gmd, TcState &st,
                                 const TcHwSnapshot &hw, uint32_t recheckDpsp) {
	TcTransition tr = {};
	tr.prevMode = st.mode;
	tr.nextMode = st.mode;
	if (!isMtlDisplay14_00(isDgpu, gmd)) {
		tr.status = HandshakeStatus::kUnsupportedPlatform;
		return tr;
	}
	if (!isMtlTcPort(st.port) || st.fia < 0 || st.fiaIdx < 0) {
		tr.status = HandshakeStatus::kNotTcPort;
		return tr;
	}
	if (st.activeLinks > 0) {
		tr.status = HandshakeStatus::kBusyActiveLink;
		return tr;
	}

	const uint8_t live = decodeLiveStatus(hw.dflexDpsp, st.fiaIdx, hw.legacyHpdLive);
	TcMode target = selectTargetMode(live, st.isLegacyPort);

	if (target == TcMode::kDisconnected) {
		return disconnectTc(isDgpu, gmd, st, hw);
	}

	const uint32_t notSafeBit = dpPhyModeStatusNotSafeBit(st.fiaIdx);
	const uint32_t readyBit   = dpPhyModeStatusCompletedBit(st.fiaIdx);

	// Direct FIA-owned modes: DP-Alt and Legacy.
	if (target == TcMode::kDpAlt || target == TcMode::kLegacy) {
		if (hw.dflexDpsp == kFiaInvalidRead || hw.dflexDppms == kFiaInvalidRead ||
		    hw.dflexDpcsss == kFiaInvalidRead) {
			tr.status = HandshakeStatus::kFiaInaccessible;
			return tr;
		}
		if ((hw.dflexDppms & readyBit) == 0) {
			// If DP-Alt PHY is not ready yet but TBT-Alt is also live on a non-legacy port,
			// fall back to TBT-Alt (matches intel_tc.c fallback).
			if (!st.isLegacyPort && (live & kLiveTbtAlt)) {
				target = TcMode::kTbtAlt;
			} else {
				tr.status = HandshakeStatus::kPhyNotReady;
				return tr;
			}
		}
	}

	if (target == TcMode::kDpAlt || target == TcMode::kLegacy) {
		// Step 1: Take ownership (PORT_BUF_CTL1 bit 6) & exit Safe Mode (DFLEXDPCSSS NOT_SAFE=1).
		// Step 2: Re-check live status & Pin Assignment; roll back to Safe Mode on loss/invalid pin.
		const uint8_t liveAfter = decodeLiveStatus(recheckDpsp, st.fiaIdx, hw.legacyHpdLive);
		const bool stillLive = (target == TcMode::kLegacy) ? ((liveAfter & kLiveLegacy) != 0)
		                                                   : ((liveAfter & kLiveDpAlt) != 0);
		const PinAssignment pin = decodePinAssignment(hw.dflexPa1, st.fiaIdx);
		const LaneConfig lc = laneConfigForMode(target, pin, hw.laneReversal);

		if (!stillLive || !lc.valid) {
			// Roll back: release ownership and re-enter Safe Mode.
			tr.rolledBack       = true;
			tr.dpcsssReg        = portTxDflexDpcsss(st.fia);
			tr.dpcsssVal        = hw.dflexDpcsss & ~notSafeBit;
			tr.writeDpcsss      = true;
			tr.portBufReg       = tcPortBufCtl1(st.tcPort);
			tr.portBufVal       = hw.portBufCtl1 & ~(kPortBufTcOwnership | kPortBufIoSelectTbt);
			tr.writePortBufCtl1 = true;
			st.mode             = TcMode::kDisconnected;
			st.phyOwned         = false;
			st.safeMode         = true;
			st.lanes            = {};
			tr.nextMode         = TcMode::kDisconnected;
			tr.status           = !stillLive ? HandshakeStatus::kLiveLostAfterOwn
			                                 : HandshakeStatus::kInvalidPinAssign;
			return tr;
		}

		tr.dpcsssReg        = portTxDflexDpcsss(st.fia);
		tr.dpcsssVal        = hw.dflexDpcsss | notSafeBit;
		tr.writeDpcsss      = true;
		tr.portBufReg       = tcPortBufCtl1(st.tcPort);
		uint32_t pb         = (hw.portBufCtl1 & ~kPortBufIoSelectTbt) | kPortBufTcOwnership;
		if (hw.laneReversal) pb |= kPortBufReversal;
		else pb &= ~kPortBufReversal;
		tr.portBufVal       = pb;
		tr.writePortBufCtl1 = true;

		st.mode     = target;
		st.phyOwned = true;
		st.safeMode = false;
		st.lanes    = lc;
		tr.nextMode = target;
		tr.status   = HandshakeStatus::kOk;
		return tr;
	}

	// TBT-Alt mode: keep PHY in Safe Mode (USB/TBT router owns PHY), clear ownership, select TBT IO.
	tr.dpcsssReg        = portTxDflexDpcsss(st.fia);
	tr.dpcsssVal        = (hw.dflexDpcsss == kFiaInvalidRead ? 0u : hw.dflexDpcsss) & ~notSafeBit;
	tr.writeDpcsss      = (hw.dflexDpcsss != kFiaInvalidRead) && ((hw.dflexDpcsss & notSafeBit) != 0 || !st.safeMode);
	tr.portBufReg       = tcPortBufCtl1(st.tcPort);
	tr.portBufVal       = (hw.portBufCtl1 & ~kPortBufTcOwnership) | kPortBufIoSelectTbt;
	tr.writePortBufCtl1 = true;

	st.mode     = TcMode::kTbtAlt;
	st.phyOwned = false;
	st.safeMode = true;
	st.lanes    = laneConfigForMode(TcMode::kTbtAlt, PinAssignment::kNone, false);
	tr.nextMode = TcMode::kTbtAlt;
	tr.status   = HandshakeStatus::kOk;
	return tr;
}

// ---- MTL HDMI / TMDS GMBUS pin map & 600 MHz / SCDC 340 MHz validation (intel_gmbus.c, intel_hdmi.c) ---------------
// South Display Engine / PCH GMBUS register offsets on MTL (MTP PCH).
constexpr uint32_t kPchGmbus0 = 0xC5100u; // Clock / Port Select
constexpr uint32_t kPchGmbus1 = 0xC5104u; // Command / Status
constexpr uint32_t kPchGmbus2 = 0xC5108u; // Status
constexpr uint32_t kPchGmbus3 = 0xC510Cu; // Data Buffer
constexpr uint32_t kPchGmbus4 = 0xC5110u; // Interrupt Mask
constexpr uint32_t kPchGmbus5 = 0xC5120u; // 2-Byte Index

// MTP GMBUS pin numbers (GMBUS0 bits 4:0)
constexpr uint8_t kGmbusPinDdiA = 1u;  // GMBUS_PIN_1_BXT
constexpr uint8_t kGmbusPinDdiB = 2u;  // GMBUS_PIN_2_BXT (onboard HDMI/DP)
constexpr uint8_t kGmbusPinTc1  = 9u;  // GMBUS_PIN_9_TC1_ICP
constexpr uint8_t kGmbusPinTc2  = 10u; // GMBUS_PIN_10_TC2_ICP
constexpr uint8_t kGmbusPinTc3  = 11u; // GMBUS_PIN_11_TC3_ICP
constexpr uint8_t kGmbusPinTc4  = 12u; // GMBUS_PIN_12_TC4_ICP

// Return the MTP GMBUS0 pin index for a Meteor Lake HDMI-capable port (DDI B, TC1..TC4).
// Returns 0 for BMG / non-14.00, DDI A (eDP), or invalid ports.
constexpr uint8_t hdmiGmbusPin(bool isDgpu, uint32_t gmd, int port) {
	if (!isMtlDisplay14_00(isDgpu, gmd)) return 0u;
	if (port == kPortB) return kGmbusPinDdiB;
	if (port >= kPortTc1 && port <= kPortTc4) return (uint8_t)(kGmbusPinTc1 + (port - kPortTc1));
	return 0u;
}

// HDMI 1.4 / 2.0 TMDS limits (kHz) and SCDC registers (HDMI 2.0 §10.4)
constexpr uint32_t kHdmiMinTmdsKhz       = 25000u;
constexpr uint32_t kHdmiScdcThresholdKhz = 340000u; // > 340 MHz requires SCDC scrambling + 1/40 ratio
constexpr uint32_t kHdmiMaxTmdsKhz       = 600000u; // HDMI 2.0 18 Gbps TMDS ceiling (e.g. 4K60 8bpc = 594 MHz)
constexpr uint8_t  kScdcI2cAddr          = 0x54u;   // 7-bit I2C slave address
constexpr uint8_t  kScdcTmdsConfigReg    = 0x20u;
constexpr uint8_t  kScdcScramblingEnable = 1u << 0;
constexpr uint8_t  kScdcTmdsBitClkRatio  = 1u << 1; // 1 = 1/40 ratio (> 340 MHz), 0 = 1/10 ratio

// Compute TMDS character clock in kHz for RGB/YCbCr444 at 8, 10, or 12 bpc. Returns 0 on invalid inputs.
constexpr uint32_t hdmiTmdsClockKhz(uint32_t pixelClockKhz, uint8_t bpc) {
	if (pixelClockKhz == 0u || pixelClockKhz > 1000000u) return 0u;
	switch (bpc) {
	case 8:  return pixelClockKhz;
	case 10: return (uint32_t)(((uint64_t)pixelClockKhz * 5ull) / 4ull);
	case 12: return (uint32_t)(((uint64_t)pixelClockKhz * 3ull) / 2ull);
	default: return 0u;
	}
}

enum class HdmiStatus : uint8_t {
	kOk = 0,
	kUnsupportedPlatform,
	kUnsupportedPort,      // e.g. DDI A eDP or invalid port
	kUnsupportedTcMode,    // HDMI cannot run over TBT-Alt or native DP-Alt (requires DDI B or Legacy TC)
	kInvalidBpcOrClock,    // Unsupported bpc or pixel clock == 0
	kBelowMinClock,        // TMDS < 25 MHz
	kExceedsSourceMax,     // TMDS > 600 MHz
	kExceedsSinkMax,       // TMDS > sinkMaxTmdsKhz
	kSinkMissingScdc,      // TMDS > 340 MHz but sink does not advertise SCDC
};

struct HdmiPlan {
	HdmiStatus status     = HdmiStatus::kOk;
	uint8_t gmbusPin      = 0;
	uint32_t tmdsClockKhz = 0;
	bool scdcRequired     = false; // TMDS > 340 MHz
	bool scrambleEnable   = false; // SCDC TMDS_CONFIG bit 0
	bool highBitClkRatio  = false; // SCDC TMDS_CONFIG bit 1 (1/40 clock ratio)
	uint8_t scdcTmdsCfg   = 0;     // value to write to SCDC register 0x20 when SCDC active
};

// Validate and plan HDMI TMDS link parameters on Meteor Lake Display 14.00.
// `tcMode` is ignored for DDI B (C10); for TC1..TC4 it must be TcMode::kLegacy.
constexpr HdmiPlan planHdmiTmds(bool isDgpu, uint32_t gmd, int port, TcMode tcMode,
                                uint32_t pixelClockKhz, uint8_t bpc,
                                uint32_t sinkMaxTmdsKhz, bool sinkHasScdc,
                                bool sinkLte340Scramble = false) {
	HdmiPlan p = {};
	if (!isMtlDisplay14_00(isDgpu, gmd)) {
		p.status = HdmiStatus::kUnsupportedPlatform;
		return p;
	}
	const uint8_t pin = hdmiGmbusPin(isDgpu, gmd, port);
	if (pin == 0u) {
		p.status = HdmiStatus::kUnsupportedPort;
		return p;
	}
	if (isMtlTcPort(port) && tcMode != TcMode::kLegacy) {
		p.status = HdmiStatus::kUnsupportedTcMode;
		return p;
	}
	const uint32_t tmds = hdmiTmdsClockKhz(pixelClockKhz, bpc);
	if (tmds == 0u) {
		p.status = HdmiStatus::kInvalidBpcOrClock;
		return p;
	}
	if (tmds < kHdmiMinTmdsKhz) {
		p.status = HdmiStatus::kBelowMinClock;
		return p;
	}
	if (tmds > kHdmiMaxTmdsKhz) {
		p.status = HdmiStatus::kExceedsSourceMax;
		return p;
	}
	if (sinkMaxTmdsKhz > 0u && tmds > sinkMaxTmdsKhz) {
		p.status = HdmiStatus::kExceedsSinkMax;
		return p;
	}
	const bool highTmds = tmds > kHdmiScdcThresholdKhz;
	if (highTmds && !sinkHasScdc) {
		p.status = HdmiStatus::kSinkMissingScdc;
		return p;
	}
	p.status          = HdmiStatus::kOk;
	p.gmbusPin        = pin;
	p.tmdsClockKhz    = tmds;
	p.scdcRequired    = highTmds;
	p.highBitClkRatio = highTmds;
	p.scrambleEnable  = highTmds || (sinkHasScdc && sinkLte340Scramble);
	p.scdcTmdsCfg     = (p.scrambleEnable ? kScdcScramblingEnable : 0u) |
	                    (p.highBitClkRatio ? kScdcTmdsBitClkRatio : 0u);
	return p;
}

} // namespace intelxetc

#endif // INTELXETC_HPP
