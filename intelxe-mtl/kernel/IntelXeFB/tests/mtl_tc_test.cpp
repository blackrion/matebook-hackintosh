// SPDX-License-Identifier: MIT
// Golden-vector offline host test for Meteor Lake Display 14.00 TCSS / FIA and HDMI TMDS/GMBUS.
// Build: c++ -std=c++17 -Wall -Wextra -I.. mtl_tc_test.cpp -o mtl_tc_test && ./mtl_tc_test
#include "IntelXeTc.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace intelxetc;

static constexpr uint32_t kGmdMtl14_00 = (14u << 22) | (0u << 14);
static constexpr uint32_t kGmdBmg14_01 = (14u << 22) | (1u << 14);
static constexpr uint32_t kGmdGen13_00 = (13u << 22) | (0u << 14);

static void testPlatformIsolation() {
	assert(displayMajor(kGmdMtl14_00) == 14u && displayMinor(kGmdMtl14_00) == 0u);
	assert(displayMajor(kGmdBmg14_01) == 14u && displayMinor(kGmdBmg14_01) == 1u);

	// Only MTL UMA Display 14.00 is accepted.
	assert(isMtlDisplay14_00(false, kGmdMtl14_00));
	// BMG discrete GPU (even with 14.00 GMD) or Display 14.01 MUST be rejected.
	assert(!isMtlDisplay14_00(true, kGmdMtl14_00));
	assert(!isMtlDisplay14_00(true, kGmdBmg14_01));
	assert(!isMtlDisplay14_00(false, kGmdBmg14_01));
	assert(!isMtlDisplay14_00(false, kGmdGen13_00));
	assert(!isMtlDisplay14_00(false, 0xFFFFFFFFu));

	// BMG cannot query portInfo, initTcState, updateTcMode, or planHdmiTmds.
	PortInfo pi = {};
	assert(!portInfo(true, kGmdBmg14_01, kPortTc1, &pi));
	assert(!portInfo(false, kGmdBmg14_01, kPortTc1, &pi));

	TcState st = {};
	assert(!initTcState(true, kGmdBmg14_01, kPortTc1, false, &st));
	assert(initTcState(false, kGmdMtl14_00, kPortTc1, false, &st));

	TcHwSnapshot hw = {};
	auto tr = updateTcMode(true, kGmdBmg14_01, st, hw, 0);
	assert(tr.status == HandshakeStatus::kUnsupportedPlatform);
	auto trDisc = disconnectTc(true, kGmdBmg14_01, st, hw);
	assert(trDisc.status == HandshakeStatus::kUnsupportedPlatform);

	assert(hdmiGmbusPin(true, kGmdBmg14_01, kPortB) == 0u);
	auto hp = planHdmiTmds(true, kGmdBmg14_01, kPortB, TcMode::kDisconnected, 148500, 8, 600000, true);
	assert(hp.status == HdmiStatus::kUnsupportedPlatform);
}

static void testPortAndFiaRegisterMap() {
	PortInfo p = {};

	// DDI A: eDP C10, non-TC
	assert(portInfo(false, kGmdMtl14_00, kPortA, &p));
	assert(p.phy == 0 && p.phyKind == PhyKind::kC10 && !p.isTc);
	assert(p.fia == -1 && p.fiaIdx == -1 && p.aux == 0x64010u && p.gmbusPin == 1u);
	assert(p.ddiSel == 1u && p.clkSel == (1u << 28) && !std::strcmp(p.name, "A"));

	// DDI B: HDMI/DP C10, non-TC
	assert(portInfo(false, kGmdMtl14_00, kPortB, &p));
	assert(p.phy == 1 && p.phyKind == PhyKind::kC10 && !p.isTc);
	assert(p.fia == -1 && p.fiaIdx == -1 && p.aux == 0x64110u && p.gmbusPin == 2u);
	assert(p.ddiSel == 2u && p.clkSel == (2u << 28) && !std::strcmp(p.name, "B"));

	// PORT_C (2) and out-of-range ports do not exist on MTL.
	assert(!portInfo(false, kGmdMtl14_00, 2, &p));
	assert(!portInfo(false, kGmdMtl14_00, -1, &p));
	assert(!portInfo(false, kGmdMtl14_00, 7, &p));

	// TC1..TC4: C20 PHYs F..I (5..8), FIA0 (0x163000) & FIA1 (0x16E000)
	struct GoldenTc {
		int port, phy, tcPort, fia, fiaIdx;
		uint32_t aux, bufCtl1, pa1, dppms, dpcsss, dpsp;
		uint8_t gmbus;
		const char *name;
	};
	const GoldenTc golden[4] = {
		{ kPortTc1, 5, 0, 0, 0, 0x16F210u, 0x16F200u, 0x163880u, 0x163890u, 0x163894u, 0x1638A0u,  9u, "TC1" },
		{ kPortTc2, 6, 1, 0, 1, 0x16F410u, 0x16F400u, 0x163880u, 0x163890u, 0x163894u, 0x1638A0u, 10u, "TC2" },
		{ kPortTc3, 7, 2, 1, 0, 0x16F610u, 0x16F600u, 0x16E880u, 0x16E890u, 0x16E894u, 0x16E8A0u, 11u, "TC3" },
		{ kPortTc4, 8, 3, 1, 1, 0x16F810u, 0x16F800u, 0x16E880u, 0x16E890u, 0x16E894u, 0x16E8A0u, 12u, "TC4" },
	};
	for (const auto &g : golden) {
		assert(portInfo(false, kGmdMtl14_00, g.port, &p));
		assert(p.phy == g.phy && p.phyKind == PhyKind::kC20 && p.isTc);
		assert(p.tcPort == g.tcPort && p.fia == g.fia && p.fiaIdx == g.fiaIdx);
		assert(p.aux == g.aux && p.gmbusPin == g.gmbus && !std::strcmp(p.name, g.name));
		assert(tcPortBufCtl1(p.tcPort) == g.bufCtl1);
		assert(tcssDdiStatusReg(p.tcPort) == 0x161500u + (uint32_t)p.tcPort * 4u);
		assert(portTxDflexPa1(p.fia) == g.pa1);
		assert(portTxDflexDppms(p.fia) == g.dppms);
		assert(portTxDflexDpcsss(p.fia) == g.dpcsss);
		assert(portTxDflexDpsp(p.fia) == g.dpsp);
	}
	assert(fiaBase(-1) == 0u && fiaBase(2) == 0u && tcPortBufCtl1(-1) == 0u && tcPortBufCtl1(4) == 0u);
	assert(tcssDdiStatusReg(-1) == 0u && tcssDdiStatusReg(4) == 0u);
}

static void testLiveStatusAndPinAssignments() {
	// FIA index 0: TC bit 5 (0x20), TBT bit 6 (0x40).
	// FIA index 1: TC bit 13 (0x2000), TBT bit 14 (0x4000).
	assert(tcLiveStateTcBit(0) == 0x20u && tcLiveStateTbtBit(0) == 0x40u);
	assert(tcLiveStateTcBit(1) == 0x2000u && tcLiveStateTbtBit(1) == 0x4000u);
	assert(tcLiveStateTcBit(2) == 0u && tcLiveStateTbtBit(-1) == 0u);

	assert(decodeLiveStatus(0x20u, 0, false) == kLiveDpAlt);
	assert(decodeLiveStatus(0x40u, 0, false) == kLiveTbtAlt);
	assert(decodeLiveStatus(0x60u, 0, false) == (kLiveDpAlt | kLiveTbtAlt));
	assert(decodeLiveStatus(0x2000u, 1, false) == kLiveDpAlt);
	assert(decodeLiveStatus(0x4000u, 1, false) == kLiveTbtAlt);
	assert(decodeLiveStatus(0x2000u, 0, false) == kLiveNone); // idx 1 bit must not leak to idx 0

	// TCCOLD / FIA inaccessible (0xFFFFFFFF): FIA bits ignored, only PCH legacy HPD can report live.
	assert(decodeLiveStatus(kFiaInvalidRead, 0, false) == kLiveNone);
	assert(decodeLiveStatus(kFiaInvalidRead, 0, true) == kLiveLegacy);

	// Priority: Legacy > DP-Alt > TBT-Alt
	assert(selectTargetMode(kLiveLegacy | kLiveDpAlt | kLiveTbtAlt, false) == TcMode::kLegacy);
	assert(selectTargetMode(kLiveDpAlt | kLiveTbtAlt, false) == TcMode::kDpAlt);
	assert(selectTargetMode(kLiveTbtAlt, false) == TcMode::kTbtAlt);
	assert(selectTargetMode(kLiveNone, false) == TcMode::kDisconnected);
	// Fixed legacy connector ignores DP-Alt/TBT-Alt noise.
	assert(selectTargetMode(kLiveDpAlt | kLiveTbtAlt, true) == TcMode::kDisconnected);
	assert(selectTargetMode(kLiveLegacy | kLiveTbtAlt, true) == TcMode::kLegacy);

	// Pin assignments in PORT_TX_DFLEXPA1 (nibble 0 = fiaIdx 0, nibble 1 = fiaIdx 1)
	const uint32_t pa1 = 0x43u; // idx 0 = Pin C (0x3), idx 1 = Pin D (0x4)
	assert(decodePinAssignment(pa1, 0) == PinAssignment::kC);
	assert(decodePinAssignment(pa1, 1) == PinAssignment::kD);
	assert(decodePinAssignment(0x50u, 1) == PinAssignment::kE);
	assert(decodePinAssignment(kFiaInvalidRead, 0) == PinAssignment::kNone);

	// Pin C & E: 4 lanes (0xF) in both normal and reversed orientations.
	for (PinAssignment pin : { PinAssignment::kC, PinAssignment::kE }) {
		auto norm = laneConfigForPin(pin, false);
		auto rev  = laneConfigForPin(pin, true);
		assert(norm.valid && norm.maxLanes == 4u && norm.laneMask == 0xFu && !norm.reversed);
		assert(rev.valid && rev.maxLanes == 4u && rev.laneMask == 0xFu && rev.reversed);
	}
	// Pin D & F: 2 lanes -> normal 0x3 (lanes 0..1), reversed 0xC (lanes 2..3).
	for (PinAssignment pin : { PinAssignment::kD, PinAssignment::kF }) {
		auto norm = laneConfigForPin(pin, false);
		auto rev  = laneConfigForPin(pin, true);
		assert(norm.valid && norm.maxLanes == 2u && norm.laneMask == 0x3u && !norm.reversed);
		assert(rev.valid && rev.maxLanes == 2u && rev.laneMask == 0xCu && rev.reversed);
	}
	assert(!laneConfigForPin(PinAssignment::kNone, false).valid);
	assert(!laneConfigForPin(PinAssignment::kA, false).valid);
}

static void testSafeModeAndOwnershipStateMachine() {
	TcState st = {};
	// Non-TC port cannot initialize TC state.
	assert(!initTcState(false, kGmdMtl14_00, kPortA, false, &st));
	assert(!initTcState(false, kGmdMtl14_00, kPortB, false, &st));

	// Initialize TC2 (FIA0, fiaIdx=1, PORT_BUF_CTL1=0x16F400).
	assert(initTcState(false, kGmdMtl14_00, kPortTc2, false, &st));
	assert(st.safeMode && !st.phyOwned && st.mode == TcMode::kDisconnected);

	// 1. DP-Alt connect (Pin D reversed -> 2 lanes, mask 0xC, NOT_SAFE bit 1, ownership bit 6, reversal bit 16).
	TcHwSnapshot hw = {};
	hw.dflexDpsp    = tcLiveStateTcBit(1);
	hw.dflexDppms   = dpPhyModeStatusCompletedBit(1);
	hw.dflexDpcsss  = 0u;
	hw.dflexPa1     = 0x40u; // fiaIdx 1 = Pin D
	hw.portBufCtl1  = 0u;
	hw.laneReversal = true;

	auto tr = updateTcMode(false, kGmdMtl14_00, st, hw, hw.dflexDpsp);
	assert(tr.status == HandshakeStatus::kOk && !tr.rolledBack);
	assert(tr.nextMode == TcMode::kDpAlt && st.mode == TcMode::kDpAlt);
	assert(st.phyOwned && !st.safeMode);
	assert(st.lanes.valid && st.lanes.maxLanes == 2u && st.lanes.laneMask == 0xCu && st.lanes.reversed);
	assert(tr.writeDpcsss && tr.dpcsssReg == 0x163894u && (tr.dpcsssVal & 0x2u) == 0x2u);
	assert(tr.writePortBufCtl1 && tr.portBufReg == 0x16F400u);
	assert((tr.portBufVal & kPortBufTcOwnership) && (tr.portBufVal & kPortBufReversal));
	assert((tr.portBufVal & kPortBufIoSelectTbt) == 0u);

	// 2. Active link must block disconnect or mode switch.
	st.activeLinks = 1;
	hw.dflexDpsp   = 0u;
	hw.dflexDpcsss = tr.dpcsssVal;
	hw.portBufCtl1 = tr.portBufVal;
	auto trBusy = updateTcMode(false, kGmdMtl14_00, st, hw, 0u);
	assert(trBusy.status == HandshakeStatus::kBusyActiveLink && st.mode == TcMode::kDpAlt);
	st.activeLinks = 0;

	// 3. Disconnect releases ownership and re-enters Safe Mode.
	auto trOff = updateTcMode(false, kGmdMtl14_00, st, hw, 0u);
	assert(trOff.status == HandshakeStatus::kOk && trOff.nextMode == TcMode::kDisconnected);
	assert(!st.phyOwned && st.safeMode && !st.lanes.valid);
	assert(trOff.writeDpcsss && (trOff.dpcsssVal & 0x2u) == 0u);
	assert(trOff.writePortBufCtl1 && (trOff.portBufVal & (kPortBufTcOwnership | kPortBufIoSelectTbt)) == 0u);

	// 4. Cable yank between ownership acquire and live re-check MUST roll back to Safe Mode!
	hw.dflexDpsp   = tcLiveStateTcBit(1);
	hw.dflexDppms  = dpPhyModeStatusCompletedBit(1);
	hw.dflexDpcsss = 0u;
	hw.dflexPa1    = 0x30u; // Pin C
	hw.portBufCtl1 = 0u;
	auto trYank = updateTcMode(false, kGmdMtl14_00, st, hw, 0u /* live gone on recheck */);
	assert(trYank.status == HandshakeStatus::kLiveLostAfterOwn && trYank.rolledBack);
	assert(st.mode == TcMode::kDisconnected && !st.phyOwned && st.safeMode);
	assert((trYank.dpcsssVal & 0x2u) == 0u && (trYank.portBufVal & kPortBufTcOwnership) == 0u);

	// 5. Invalid Pin Assignment in DP-Alt MUST roll back to Safe Mode!
	hw.dflexPa1 = 0x00u; // Pin None
	auto trBadPin = updateTcMode(false, kGmdMtl14_00, st, hw, hw.dflexDpsp);
	assert(trBadPin.status == HandshakeStatus::kInvalidPinAssign && trBadPin.rolledBack);
	assert(st.mode == TcMode::kDisconnected && !st.phyOwned && st.safeMode);

	// 6. DP-Alt PHY not ready, but TBT-Alt also live -> fallback to TBT-Alt (Safe Mode stays ON, IO_SELECT_TBT=1).
	hw.dflexDpsp  = tcLiveStateTcBit(1) | tcLiveStateTbtBit(1);
	hw.dflexDppms = 0u; // COMPLETED bit not set
	auto trTbt = updateTcMode(false, kGmdMtl14_00, st, hw, hw.dflexDpsp);
	assert(trTbt.status == HandshakeStatus::kOk && trTbt.nextMode == TcMode::kTbtAlt);
	assert(!st.phyOwned && st.safeMode && st.lanes.maxLanes == 4u && st.lanes.laneMask == 0u);
	assert((trTbt.portBufVal & kPortBufIoSelectTbt) && !(trTbt.portBufVal & kPortBufTcOwnership));

	// 7. DP-Alt PHY not ready with no TBT fallback -> kPhyNotReady.
	st.mode = TcMode::kDisconnected;
	hw.dflexDpsp  = tcLiveStateTcBit(1);
	hw.dflexDppms = 0u;
	auto trNotReady = updateTcMode(false, kGmdMtl14_00, st, hw, hw.dflexDpsp);
	assert(trNotReady.status == HandshakeStatus::kPhyNotReady);

	// 8. TCCOLD / FIA inaccessible (0xFFFFFFFF) during DP-Alt connect -> kFiaInaccessible.
	TcState leg = {};
	assert(initTcState(false, kGmdMtl14_00, kPortTc3, true, &leg));
	TcHwSnapshot hwLeg = {};
	hwLeg.dflexDpsp     = kFiaInvalidRead;
	hwLeg.dflexDppms    = kFiaInvalidRead;
	hwLeg.dflexDpcsss   = kFiaInvalidRead;
	hwLeg.legacyHpdLive = true;
	auto trCold = updateTcMode(false, kGmdMtl14_00, leg, hwLeg, kFiaInvalidRead);
	assert(trCold.status == HandshakeStatus::kFiaInaccessible);

	// 9. Legacy TC3 connect succeeds with 4 lanes even when Pin Assignment register is 0.
	hwLeg.dflexDpsp   = 0u;
	hwLeg.dflexDppms  = dpPhyModeStatusCompletedBit(0); // TC3 is FIA1 idx 0
	hwLeg.dflexDpcsss = 0u;
	hwLeg.dflexPa1    = 0u;
	auto trLeg = updateTcMode(false, kGmdMtl14_00, leg, hwLeg, 0u);
	assert(trLeg.status == HandshakeStatus::kOk && trLeg.nextMode == TcMode::kLegacy);
	assert(leg.phyOwned && !leg.safeMode && leg.lanes.maxLanes == 4u && leg.lanes.laneMask == 0xFu);
	assert(trLeg.dpcsssReg == 0x16E894u && (trLeg.dpcsssVal & 0x1u) == 0x1u);
	assert(trLeg.portBufReg == 0x16F600u && (trLeg.portBufVal & kPortBufTcOwnership));
}

static void testHdmiGmbusAndScdcThresholds() {
	// MTP GMBUS pins: DDI B -> 2, TC1..TC4 -> 9..12, DDI A -> 0 (not HDMI).
	assert(hdmiGmbusPin(false, kGmdMtl14_00, kPortA) == 0u);
	assert(hdmiGmbusPin(false, kGmdMtl14_00, kPortB) == 2u);
	assert(hdmiGmbusPin(false, kGmdMtl14_00, kPortTc1) == 9u);
	assert(hdmiGmbusPin(false, kGmdMtl14_00, kPortTc2) == 10u);
	assert(hdmiGmbusPin(false, kGmdMtl14_00, kPortTc3) == 11u);
	assert(hdmiGmbusPin(false, kGmdMtl14_00, kPortTc4) == 12u);
	assert(kPchGmbus0 == 0xC5100u && kPchGmbus5 == 0xC5120u);

	// TMDS clock scaling for 8 / 10 / 12 bpc
	assert(hdmiTmdsClockKhz(148500, 8) == 148500u);
	assert(hdmiTmdsClockKhz(297000, 10) == 371250u); // 4K30 10bpc crosses 340 MHz -> needs SCDC!
	assert(hdmiTmdsClockKhz(297000, 12) == 445500u);
	assert(hdmiTmdsClockKhz(594000, 8) == 594000u);  // 4K60 8bpc <= 600 MHz
	assert(hdmiTmdsClockKhz(148500, 6) == 0u);

	// 1. 1080p60 (148.5 MHz, 8bpc) on DDI B: no SCDC required.
	auto p1080 = planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 148500, 8, 340000, false);
	assert(p1080.status == HdmiStatus::kOk && p1080.gmbusPin == 2u && p1080.tmdsClockKhz == 148500u);
	assert(!p1080.scdcRequired && !p1080.scrambleEnable && !p1080.highBitClkRatio && p1080.scdcTmdsCfg == 0u);

	// 2. Exact boundary 340.000 MHz: SCDC NOT required; LTE-340 optional scrambling sets bit 0 only.
	auto p340 = planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 340000, 8, 340000, false);
	assert(p340.status == HdmiStatus::kOk && !p340.scdcRequired && p340.scdcTmdsCfg == 0u);
	auto p340Opt = planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 340000, 8, 600000, true, true);
	assert(p340Opt.status == HdmiStatus::kOk && !p340Opt.scdcRequired && p340Opt.scrambleEnable);
	assert(!p340Opt.highBitClkRatio && p340Opt.scdcTmdsCfg == kScdcScramblingEnable);

	// 3. 340.001 MHz & 4K60 (594 MHz, 8bpc): SCDC REQUIRED (scrambling + 1/40 ratio = 0x03).
	auto p341NoScdc = planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 340001, 8, 600000, false);
	assert(p341NoScdc.status == HdmiStatus::kSinkMissingScdc);

	auto p4k60 = planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 594000, 8, 600000, true);
	assert(p4k60.status == HdmiStatus::kOk && p4k60.tmdsClockKhz == 594000u);
	assert(p4k60.scdcRequired && p4k60.scrambleEnable && p4k60.highBitClkRatio);
	assert(p4k60.scdcTmdsCfg == (kScdcScramblingEnable | kScdcTmdsBitClkRatio));

	// 4. 4K30 10bpc (297 MHz pixel -> 371.25 MHz TMDS) triggers SCDC automatically.
	auto p4k30_10 = planHdmiTmds(false, kGmdMtl14_00, kPortTc1, TcMode::kLegacy, 297000, 10, 600000, true);
	assert(p4k30_10.status == HdmiStatus::kOk && p4k30_10.gmbusPin == 9u && p4k30_10.tmdsClockKhz == 371250u);
	assert(p4k30_10.scdcRequired && p4k30_10.scdcTmdsCfg == 0x03u);

	// 5. Rejects > 600 MHz, < 25 MHz, > sinkMax, DDI A eDP, and TC non-Legacy modes.
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 600001, 8, 600000, true).status == HdmiStatus::kExceedsSourceMax);
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 594000, 10, 600000, true).status == HdmiStatus::kExceedsSourceMax);
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 24999, 8, 600000, true).status == HdmiStatus::kBelowMinClock);
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortB, TcMode::kDisconnected, 297000, 8, 225000, true).status == HdmiStatus::kExceedsSinkMax);
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortA, TcMode::kDisconnected, 148500, 8, 600000, true).status == HdmiStatus::kUnsupportedPort);
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortTc1, TcMode::kTbtAlt, 148500, 8, 600000, true).status == HdmiStatus::kUnsupportedTcMode);
	assert(planHdmiTmds(false, kGmdMtl14_00, kPortTc1, TcMode::kDpAlt, 148500, 8, 600000, true).status == HdmiStatus::kUnsupportedTcMode);
}

static void testReadOnlyDiagDecoding() {
	// Verify Display 14.00 read-only diagnostic MMIO offsets
	assert(kSouthChicken1 == 0xC2000u);
	assert(kSdeIsr == 0xC4000u);
	assert(kShotplugCtlDdi == 0xC4030u);
	assert(kShotplugCtlTc == 0xC4034u);
	assert(kPicaInterruptIsr == 0x16FE50u);
	assert(ddiBufCtlReg(kPortA) == 0x64000u && ddiBufCtlReg(kPortB) == 0x64100u);
	assert(ddiBufCtlReg(kPortTc1) == 0x64300u && ddiBufCtlReg(kPortTc4) == 0x64600u);
	assert(ddiBufCtlReg(2) == 0u);
	assert(transDdiFuncCtlReg(0) == 0x60400u && transDdiFuncCtlReg(3) == 0x63400u && transDdiFuncCtlReg(4) == 0u);
	assert(sdeDdiLiveBit(kPortA) == (1u << 16) && sdeDdiLiveBit(kPortB) == (1u << 17));
	assert(sdeTcLiveBit(0) == (1u << 24) && sdeTcLiveBit(3) == (1u << 27));
	assert(picaDpAltLiveBit(0) == (1u << 16) && picaDpAltLiveBit(3) == (1u << 19));
	assert(picaTbtLiveBit(0) == (1u << 0) && picaTbtLiveBit(3) == (1u << 3));

	// 1. TCCOLD with no PICA/SDE HPD -> reports "tccold"
	auto dCold = decodeTcDiagPort(0, 0u, 0u, kFiaInvalidRead, kFiaInvalidRead, kFiaInvalidRead, kFiaInvalidRead, 0u, 0u);
	assert(dCold.fiaCold && dCold.mode == TcMode::kDisconnected);
	assert(!std::strcmp(tcModeName(dCold.mode, dCold.fiaCold), "tccold"));
	assert(!std::strcmp(pinAssignmentName(dCold.pin), "none"));

	// 2. FIA awake, nothing plugged -> reports "disconnected"
	auto dDisc = decodeTcDiagPort(1, 0u, 0u, 0x10u, 0u, 0u, 0u, 0u, 0u);
	assert(!dDisc.fiaCold && dDisc.mode == TcMode::kDisconnected);
	assert(!std::strcmp(tcModeName(dDisc.mode, dDisc.fiaCold), "disconnected"));

	// 3. PICA reports DP-Alt live on TC2 even while FIA is in TCCOLD
	const uint32_t picaDpTc2 = picaDpAltLiveBit(1);
	assert(decodePicaLiveStatus(picaDpTc2, 0u, 1) == kLiveDpAlt);
	assert(decodeMtlLiveStatus(picaDpTc2, 0u, kFiaInvalidRead, 1, 1) == kLiveDpAlt);
	auto dPicaDp = decodeTcDiagPort(1, picaDpTc2, 0u, kFiaInvalidRead, kFiaInvalidRead, kFiaInvalidRead, kFiaInvalidRead, 0u, 0u);
	assert(dPicaDp.fiaCold && dPicaDp.mode == TcMode::kDpAlt);
	assert(!std::strcmp(tcModeName(dPicaDp.mode, dPicaDp.fiaCold), "dp-alt"));

	// 4. Active DP-Alt on TC2 (FIA0 idx 1), Pin D flipped cable, owned, TCSS powered, TCSS_DDI_STATUS_READY, DDI enabled
	// Linux intel_cx0_phy.c: PHY/DDI reversal is NEVER used in DP-Alt (HW TCSS mux handles cable flip); Pin D owns LANE0 (0x1).
	auto dDp = decodeTcDiagPort(1, picaDpTc2, 0u, 0x00001C10u, 0u, 0u, 0x40u,
	                            kPortBufTcOwnership | kPortBufTcssPowerState,
	                            1u << 31, kTcssDdiStatusReady);
	assert(!dDp.fiaCold && dDp.mode == TcMode::kDpAlt && dDp.pin == PinAssignment::kD);
	assert(dDp.lanes.valid && dDp.lanes.maxLanes == 2u && dDp.lanes.laneMask == 0xCu);
	assert(!dDp.reversal && dDp.cableFlipped && dDp.ownedLaneMask == 0x1u);
	assert(dDp.phyOwned && !dDp.tbtIo && dDp.tcssPowered && dDp.phyReady && dDp.ddiEnabled);
	assert(!std::strcmp(pinAssignmentName(dDp.pin), "D"));

	// 5. TBT-Alt on TC3 (FIA1 idx 0) via PICA TBT bit
	auto dTbt = decodeTcDiagPort(2, picaTbtLiveBit(2), 0u, 0u, 0u, 0u, 0u, kPortBufIoSelectTbt, 0u);
	assert(dTbt.mode == TcMode::kTbtAlt && dTbt.tbtIo && dTbt.lanes.maxLanes == 4u && dTbt.lanes.laneMask == 0u);
	assert(!std::strcmp(tcModeName(dTbt.mode, dTbt.fiaCold), "tbt-alt"));

	// 6. Legacy HDMI/DP on TC4 (FIA1 idx 1) via SDEISR bit 27
	auto dLeg = decodeTcDiagPort(3, 0u, sdeTcLiveBit(3), 0u, dpPhyModeStatusCompletedBit(1), 0u, 0u, 0u, 0u);
	assert(dLeg.mode == TcMode::kLegacy && dLeg.lanes.maxLanes == 4u && dLeg.lanes.laneMask == 0xFu && dLeg.ownedLaneMask == 0x3u);
	assert(!std::strcmp(tcModeName(dLeg.mode, dLeg.fiaCold), "legacy"));
}

static void testMatebook14RealSiliconVectors() {
	// Real MateBook 14 2024 (MTL Display 14.00, TC2 = FIA0.1, SDEISR bit 25 floats high = 0x02010000).
	constexpr uint32_t kMbSdeFloating = 0x02010000u;

	assert(dpLaneAssignmentMask(0x00001010u, 1) == 0x0u);
	assert(dpLaneAssignmentMask(0x00001310u, 1) == 0x3u);
	assert(dpLaneAssignmentMask(0x00001C10u, 1) == 0xCu);
	assert(dpLaneAssignmentMask(0x00001F10u, 1) == 0xFu);
	assert(dpLaneAssignmentMask(kFiaInvalidRead, 1) == 0x0u);

	// Linux intel_cx0_phy.c intel_cx0_get_owned_lane_mask:
	// Pin D/F (2 lanes, whether 0x3 normal or 0xC flipped) ALWAYS owns INTEL_CX0_LANE0 (0x1); lane 1 is USB 3.2!
	assert(ownedCx0LaneMask(0x3u) == 0x1u);
	assert(ownedCx0LaneMask(0xCu) == 0x1u);
	assert(ownedCx0LaneMask(0xFu) == 0x3u);
	assert(ownedCx0LaneMask(0x0u) == 0x0u);
	assert(ownedCx0LaneMask(0x5u) == 0x0u);

	assert(ownedCx0LaneMaskForPin(PinAssignment::kC) == 0x3u && ownedCx0LaneMaskForPin(PinAssignment::kE) == 0x3u);
	assert(ownedCx0LaneMaskForPin(PinAssignment::kD) == 0x1u && ownedCx0LaneMaskForPin(PinAssignment::kF) == 0x1u);
	assert(ownedCx0LaneMaskForPin(PinAssignment::kNone) == 0x0u && ownedCx0LaneMaskForPin(PinAssignment::kA) == 0x0u);

	assert(maxLanesForPin(PinAssignment::kC) == 4u && maxLanesForPin(PinAssignment::kE) == 4u);
	assert(maxLanesForPin(PinAssignment::kD) == 2u && maxLanesForPin(PinAssignment::kF) == 2u);
	assert(maxLanesForPin(PinAssignment::kNone) == 0u && maxLanesForPin(PinAssignment::kA) == 0u);

	assert(isCableFlippedFromDpsp(0xCu) == true);
	assert(isCableFlippedFromDpsp(0x3u) == false);
	assert(isCableFlippedFromDpsp(0xFu) == false);

	// 1. Empty TC2: sde_isr=02010000, pica_isr=0, dpsp=00001010, pa1=0
	auto dEmpty = decodeTcDiagPort(1, 0u, kMbSdeFloating, 0x00001010u, 0u, 0u, 0u, 0u, 0u);
	assert(!dEmpty.picaDpAltLive && !dEmpty.picaTbtLive && dEmpty.sdeLegacyLive);
	assert(dEmpty.pin == PinAssignment::kNone && dEmpty.dpLaneMask == 0u);
	assert(dEmpty.mode == TcMode::kLegacy);

	// 2. Dock flipped without monitor: sde_isr=02010000, pica_isr=0, dpsp=00001c10, pa1=00000040
	// Must decode as dp-alt (NOT legacy!), Pin D, owned CX0 lane 0 (0x1), PHY reversal=false, diagnostic cableFlipped=true.
	auto dRevNoMon = decodeTcDiagPort(1, 0u, kMbSdeFloating, 0x00001C10u, 0u, 0u, 0x00000040u, 0u, 0u);
	assert(dRevNoMon.mode == TcMode::kDpAlt);
	assert(!std::strcmp(tcModeName(dRevNoMon.mode, dRevNoMon.fiaCold), "dp-alt"));
	assert(dRevNoMon.pin == PinAssignment::kD && dRevNoMon.dpLaneMask == 0xCu);
	assert(dRevNoMon.ownedLaneMask == 0x1u && !dRevNoMon.reversal && dRevNoMon.cableFlipped);
	assert(dRevNoMon.lanes.valid && dRevNoMon.lanes.maxLanes == 2u && dRevNoMon.lanes.laneMask == 0xCu);

	// 3. Dock normal with monitor HPD: sde_isr=02010000, pica_isr=00020000, dpsp=00001310, pa1=00000040
	// Must decode as dp-alt (NOT legacy!), Pin D, owned CX0 lane 0 (0x1), PHY reversal=false, cableFlipped=false.
	auto dNormMon = decodeTcDiagPort(1, 0x00020000u, kMbSdeFloating, 0x00001310u, 0u, 0u, 0x00000040u, 0u, 0u);
	assert(dNormMon.mode == TcMode::kDpAlt && dNormMon.picaDpAltLive && dNormMon.sdeLegacyLive);
	assert(!std::strcmp(tcModeName(dNormMon.mode, dNormMon.fiaCold), "dp-alt"));
	assert(dNormMon.pin == PinAssignment::kD && dNormMon.dpLaneMask == 0x3u);
	assert(dNormMon.ownedLaneMask == 0x1u && !dNormMon.reversal && !dNormMon.cableFlipped);
	assert(dNormMon.lanes.valid && dNormMon.lanes.maxLanes == 2u && dNormMon.lanes.laneMask == 0x3u);
}

static void testTcPhyConnectDisconnect() {
	struct MockMmio {
		uint32_t pica = 0;
		uint32_t dpsp = 0;
		uint32_t pa1 = 0;
		uint32_t ddiSt = 0;
		uint32_t buf1 = 0;
		bool tccoldUntilWake = false;
		bool autoDdiReady = true;
		bool autoPowerAck = true;
		bool yankOnOwn = false;
		uint32_t wakeDelayUs = 0;
		uint32_t powerOffDelayUs = 0;
		uint32_t pwrReqSinceUs = 0;
		uint32_t pwrOffSinceUs = 0;
		bool pwrReqActive = false;
		bool pwrOffPending = false;
		mutable uint32_t legacyFiaReads = 0;
		uint32_t legacyFiaWrites = 0;
		uint32_t writes = 0;
		uint32_t delaysUs = 0;

		bool awake() const {
			if (!tccoldUntilWake) return true;
			return pwrReqActive && (delaysUs - pwrReqSinceUs) >= wakeDelayUs;
		}
		uint32_t rd(uint32_t off) const {
			if (off == portTxDflexDppms(0) || off == portTxDflexDpcsss(0)) {
				++legacyFiaReads;
				return 0u;
			}
			if (off == kPicaInterruptIsr) return pica;
			if (off == tcssDdiStatusReg(1)) {
				if (!awake()) return kFiaInvalidRead;
				return ddiSt;
			}
			if (off == portTxDflexDpsp(0)) return awake() ? dpsp : kFiaInvalidRead;
			if (off == portTxDflexPa1(0)) return awake() ? pa1 : kFiaInvalidRead;
			if (off == tcPortBufCtl1(1)) {
				uint32_t v = buf1;
				if (pwrOffPending && (delaysUs - pwrOffSinceUs) < powerOffDelayUs)
					v |= kPortBufTcssPowerState;
				return v;
			}
			return 0u;
		}
		void wr(uint32_t off, uint32_t v) {
			++writes;
			if (off == portTxDflexDpcsss(0) || off == portTxDflexDppms(0)) {
				++legacyFiaWrites;
				return;
			}
			if (off == tcPortBufCtl1(1)) {
				const bool prevReq = (buf1 & kPortBufTcssPowerReq) != 0u;
				const bool nextReq = (v & kPortBufTcssPowerReq) != 0u;
				buf1 = v;
				if (nextReq) {
					if (!prevReq) { pwrReqActive = true; pwrReqSinceUs = delaysUs; }
					pwrOffPending = false;
					if (autoDdiReady) ddiSt |= kTcssDdiStatusReady;
					if (autoPowerAck) buf1 |= kPortBufTcssPowerState;
				} else {
					pwrReqActive = false;
					if (autoPowerAck) {
						buf1 &= ~kPortBufTcssPowerState;
						if (powerOffDelayUs > 0u) { pwrOffPending = true; pwrOffSinceUs = delaysUs; }
					}
				}
				if (yankOnOwn && (v & kPortBufTcOwnership)) pica = 0u;
			}
		}
	};

	auto runConnect = [](MockMmio &m, int tcPort, TcConnectResult *out) {
		return tcPhyConnect(tcPort,
			[&](uint32_t off) { return m.rd(off); },
			[&](uint32_t off, uint32_t v) { m.wr(off, v); },
			[&](uint32_t us) { m.delaysUs += us; },
			out);
	};
	auto runDisconnect = [](MockMmio &m, int tcPort) {
		tcPhyDisconnect(tcPort,
			[&](uint32_t off) { return m.rd(off); },
			[&](uint32_t off, uint32_t v) { m.wr(off, v); },
			[&](uint32_t us) { m.delaysUs += us; });
	};

	// 1. Happy path: TC2 Pin D normal (MateBook 14 2024 real dock vector) + disconnect waits for TCSS_POWER_STATE == 0
	{
		MockMmio m = {};
		m.pica = 0x00020000u;
		m.dpsp = 0x00001310u;
		m.pa1 = 0x00000040u;
		m.buf1 = kPortBufIoSelectTbt; // stale TBT bit must be cleared
		m.powerOffDelayUs = 300u;
		TcConnectResult res = {};
		assert(runConnect(m, 1, &res));
		assert(res.ok && res.tcPort == 1 && res.fia == 0 && res.fiaIdx == 1);
		assert(res.pin == PinAssignment::kD && res.dpLaneMask == 0x3u && res.ownedLaneMask == 0x1u);
		assert(res.maxLanes == 2u && !res.reversed && !res.cableFlipped);
		assert(res.tcssPowered && res.phyOwned && res.ddiStatusReady);
		assert((m.buf1 & kPortBufIoSelectTbt) == 0u);
		assert((m.buf1 & kPortBufTcOwnership) != 0u);
		assert(m.legacyFiaReads == 0u && m.legacyFiaWrites == 0u);

		const uint32_t beforeDisc = m.delaysUs;
		runDisconnect(m, 1);
		assert((m.delaysUs - beforeDisc) >= 300u);
		assert((m.rd(tcPortBufCtl1(1)) & (kPortBufTcOwnership | kPortBufIoSelectTbt | kPortBufTcssPowerReq | kPortBufTcssPowerState)) == 0u);
		assert(m.legacyFiaReads == 0u && m.legacyFiaWrites == 0u);
	}

	// 2. Happy path: TC2 Pin D flipped (dpsp=00001C10) -> STILL owns LANE0 (0x1) & reversed=false, cableFlipped=true!
	{
		MockMmio m = {};
		m.pica = 0x00020000u;
		m.dpsp = 0x00001C10u;
		m.pa1 = 0x00000040u;
		TcConnectResult res = {};
		assert(runConnect(m, 1, &res));
		assert(res.ok && res.pin == PinAssignment::kD && res.dpLaneMask == 0xCu);
		assert(res.ownedLaneMask == 0x1u && res.maxLanes == 2u && !res.reversed && res.cableFlipped);
		assert(m.legacyFiaReads == 0u && m.legacyFiaWrites == 0u);
	}

	// 3. Happy path: Pure USB-C DP monitor starting in TCCOLD (FIA/TCSS read 0xFFFFFFFF until TCSS_POWER_REQUEST wakes it)
	{
		MockMmio m = {};
		m.pica = 0x00020000u;
		m.dpsp = 0x00001F10u;
		m.pa1 = 0x00000030u; // Pin C, 4 lanes
		m.tccoldUntilWake = true;
		m.wakeDelayUs = 500u;
		TcConnectResult res = {};
		assert(runConnect(m, 1, &res));
		assert(res.ok && res.pin == PinAssignment::kC && res.ownedLaneMask == 0x3u && res.maxLanes == 4u);
		assert(!res.reversed && !res.cableFlipped && res.ddiStatusReady && res.tcssPowered && res.phyOwned);
		assert(m.delaysUs >= 500u && m.legacyFiaReads == 0u && m.legacyFiaWrites == 0u);
	}

	// 4. Fail-closed pre-flight checks: zero MMIO writes!
	{
		MockMmio m = {};
		TcConnectResult res = {};
		m.pica = picaTbtLiveBit(1); // TBT-Alt only
		assert(!runConnect(m, 1, &res) && m.writes == 0u && !std::strcmp(res.failReason, "tbt-alt-unsupported"));

		m.pica = 0u;
		assert(!runConnect(m, 1, &res) && m.writes == 0u && !std::strcmp(res.failReason, "no-dp-alt-hpd"));

		m.pica = kFiaInvalidRead;
		assert(!runConnect(m, 1, &res) && m.writes == 0u && !std::strcmp(res.failReason, "pica-invalid"));
	}

	// 5. Mid-handshake failures MUST auto-rollback via tcPhyDisconnect
	{
		// TCSS_DDI_STATUS_READY timeout (500 ms ceiling)
		MockMmio m = {};
		m.pica = 0x00020000u; m.dpsp = 0x00001310u; m.pa1 = 0x40u;
		m.autoDdiReady = false;
		TcConnectResult res = {};
		assert(!runConnect(m, 1, &res) && !std::strcmp(res.failReason, "tcss-ddi-ready-timeout"));
		assert(m.delaysUs == 500000u);
		assert((m.buf1 & (kPortBufTcssPowerReq | kPortBufTcOwnership | kPortBufTcssPowerState)) == 0u);
	}
	{
		// TCSS_POWER_STATE timeout (5 ms ceiling)
		MockMmio m = {};
		m.pica = 0x00020000u; m.dpsp = 0x00001310u; m.pa1 = 0x40u;
		m.autoPowerAck = false;
		TcConnectResult res = {};
		assert(!runConnect(m, 1, &res) && !std::strcmp(res.failReason, "tcss-power-timeout"));
		assert(m.delaysUs == 5000u);
		assert((m.buf1 & (kPortBufTcssPowerReq | kPortBufTcOwnership)) == 0u);
	}
	{
		// Cable yank during handshake -> auto-rollback OWNERSHIP, IO_SELECT_TBT, TCSS_POWER_REQ
		MockMmio m = {};
		m.pica = 0x00020000u; m.dpsp = 0x00001310u; m.pa1 = 0x40u;
		m.yankOnOwn = true;
		TcConnectResult res = {};
		assert(!runConnect(m, 1, &res) && !std::strcmp(res.failReason, "dp-alt-hpd-lost"));
		assert((m.buf1 & (kPortBufTcssPowerReq | kPortBufTcOwnership | kPortBufIoSelectTbt | kPortBufTcssPowerState)) == 0u);
	}
	{
		// Invalid Pin Assignment after TCSS wake -> auto-rollback
		MockMmio m = {};
		m.pica = 0x00020000u; m.dpsp = 0x00001310u; m.pa1 = 0u;
		TcConnectResult res = {};
		assert(!runConnect(m, 1, &res) && !std::strcmp(res.failReason, "invalid-pin"));
		assert((m.buf1 & (kPortBufTcssPowerReq | kPortBufTcOwnership | kPortBufIoSelectTbt | kPortBufTcssPowerState)) == 0u);
	}
}

int main() {
	testPlatformIsolation();
	testPortAndFiaRegisterMap();
	testLiveStatusAndPinAssignments();
	testSafeModeAndOwnershipStateMachine();
	testHdmiGmbusAndScdcThresholds();
	testReadOnlyDiagDecoding();
	testMatebook14RealSiliconVectors();
	testTcPhyConnectDisconnect();
	std::puts("mtl_tc_test PASS");
	return 0;
}
