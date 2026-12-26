// SPDX-License-Identifier: MIT
// Host unit tests for IntelXeBpc10.hpp (Display 14.00 native 10-bpc eDP link
// reconfiguration, exact DATA_M 30/24 scaling, BSpec sequence, and atomic rollback).
#include "IntelXeBpc10.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace xebpc10;

static AdmissionInput makeMatebookGoldenInput() {
	// Real MateBook 14 2024 (Meteor Lake 8086:7D55 + EDO142 2880x1920@120Hz OLED)
	// captured from `sysctl debug.intelxefb_panel_snapshot`.
	AdmissionInput in = {};
	in.optIn         = true;
	in.isUma         = true;
	in.isInternal    = true;
	in.pipe          = 0;
	in.live          = true;
	in.dscActive     = false;
	in.vrrActive     = false;
	in.psrActive     = false;
	in.fbcActive     = false;
	in.dcStatesOn    = false;
	in.extraPlanesOn = false;
	in.rolledBack    = false;
	in.edidBpc       = 10u;
	in.transconf     = 0xC0000000u; // Enable + State=1
	in.ddiFuncCtl    = 0x8A000006u; // Enable, DDI A, DP SST, 8-bpc, 4 lanes
	in.msaMisc       = 0x00000021u; // Sync=1, 8-bpc (0x20), RGB
	in.pipeMisc      = 0x01000010u; // GOP bit 24 + dither=1, BPC_8
	in.dataM         = 0x7E5EA9C1u; // TU=64, M=6,203,841 (73.95%)
	in.dataN         = 0x00800000u; // N=8,388,608
	in.dpcdMaxLanes  = 4u;
	return in;
}

static AdmissionInput makeMatebookFixedVrrInput() {
	// Real MateBook 14 2024 BIOS GOP Fixed-RR VRR TG state captured on hardware:
	// TRANS_VRR_CTL=0xa000007f (ENABLE | FLIP_LINE_EN | guard=127),
	// VMIN=VMAX=FLIPLINE=2047 (fVT-1 for 2048), TRANS_PUSH=0x80000000 (EN).
	AdmissionInput in = makeMatebookGoldenInput();
	in.vrrCtl      = 0xA000007Fu;
	in.vrrVmin     = 2047u;
	in.vrrVmax     = 2047u;
	in.vrrFlipline = 2047u;
	in.transPush   = 0x80000000u;
	in.expectedVt  = 2048u;
	return in;
}

static void testEdidAndDpcdHelpers() {
	uint8_t edid[128] = {};
	edid[18] = 1u; edid[19] = 4u; edid[20] = 0xB5u; // EDO142 real bytes: EDID 1.4, digital DP, 10 bpc
	assert(edidBpc(edid, sizeof edid) == 10u);
	assert(edidBpc(edid, 127u) == 0u);
	assert(edidBpc(nullptr, 128u) == 0u);

	edid[20] = 0x95u; assert(edidBpc(edid, 128u) == 6u);
	edid[20] = 0xA5u; assert(edidBpc(edid, 128u) == 8u);
	edid[20] = 0xC5u; assert(edidBpc(edid, 128u) == 12u);
	edid[20] = 0xD5u; assert(edidBpc(edid, 128u) == 14u);
	edid[20] = 0xE5u; assert(edidBpc(edid, 128u) == 16u);
	edid[20] = 0x85u; assert(edidBpc(edid, 128u) == 0u); // undefined
	edid[20] = 0xF5u; assert(edidBpc(edid, 128u) == 0u); // reserved
	edid[20] = 0x35u; assert(edidBpc(edid, 128u) == 0u); // analog
	edid[19] = 3u; edid[20] = 0xB5u; assert(edidBpc(edid, 128u) == 0u); // EDID 1.3

	const uint8_t ok4[3] = {0x77u, 0x77u, 0x01u};
	assert(dpcdLinkOk(ok4, 4u));
	assert(dpcdLinkOk(ok4, 2u));
	assert(dpcdLinkOk(ok4, 1u));
	assert(!dpcdLinkOk(ok4, 0u));
	assert(!dpcdLinkOk(ok4, 3u));
	assert(!dpcdLinkOk(nullptr, 4u));

	const uint8_t noAlign[3] = {0x77u, 0x77u, 0x00u};
	assert(!dpcdLinkOk(noAlign, 4u));
	const uint8_t lane3Bad[3] = {0x77u, 0x37u, 0x01u};
	assert(!dpcdLinkOk(lane3Bad, 4u));
	assert(dpcdLinkOk(lane3Bad, 2u));
	const uint8_t lane0Bad[3] = {0x76u, 0x77u, 0x01u};
	assert(!dpcdLinkOk(lane0Bad, 1u));

	assert(ddiLanes(0x8A000000u) == 1u);
	assert(ddiLanes(0x8A000002u) == 2u);
	assert(ddiLanes(0x8A000006u) == 4u);
	assert(ddiLanes(0x8A000004u) == 0u); // 3 lanes invalid
	assert(ddiLanes(0x8A00000Eu) == 0u);
}

static void testDataMScalingGoldenAndBounds() {
	uint32_t out = 0;
	// MateBook 14 2024 exact golden vector:
	//   M_8 = 0x5EA9C1 (6,203,841), N = 0x800000 (8,388,608) -> 73.95%
	//   M_10 = round(6,203,841 * 30 / 24) = (6,203,841 * 5 + 2) / 4 = 7,754,801 = 0x765431 -> 92.44%
	assert(scaleDataM8To10(0x7E5EA9C1u, 0x00800000u, kMaxLinkUtilPct, out));
	assert(out == 0x7E765431u);
	assert((out & kTuSizeMask) == (63u << kTuSizeShift)); // TU=64 preserved
	assert((out & kDataMNMask) == 0x765431u);

	// Rounding boundary: 4*5/4 = 5; (5*5+2)/4 = 6; (6*5+2)/4 = 8; (7*5+2)/4 = 9
	assert(scaleDataM8To10(0x7E000004u, 0x00800000u, 98u, out) && (out & kDataMNMask) == 5u);
	assert(scaleDataM8To10(0x7E000005u, 0x00800000u, 98u, out) && (out & kDataMNMask) == 6u);
	assert(scaleDataM8To10(0x7E000006u, 0x00800000u, 98u, out) && (out & kDataMNMask) == 8u);
	assert(scaleDataM8To10(0x7E000007u, 0x00800000u, 98u, out) && (out & kDataMNMask) == 9u);

	// Exceeds 98% headroom (e.g. 79% * 1.25 = 98.75% -> rejected even though < 100%)
	const uint32_t m79 = (0x800000u * 79u) / 100u;
	assert(!scaleDataM8To10(0x7E000000u | m79, 0x00800000u, 98u, out));
	assert(scaleDataM8To10(0x7E000000u | m79, 0x00800000u, 99u, out));

	// Exceeds 100% (M_10 >= N -> rejected)
	const uint32_t m80 = (0x800000u * 80u) / 100u;
	assert(!scaleDataM8To10(0x7E000000u | m80, 0x00800000u, 100u, out));

	// Invalid TU (<32 or >64) and zero/bad M or N
	assert(!scaleDataM8To10((30u << kTuSizeShift) | 0x5EA9C1u, 0x00800000u, 98u, out)); // TU=31
	assert(scaleDataM8To10((31u << kTuSizeShift) | 0x5EA9C1u, 0x00800000u, 98u, out));  // TU=32 ok
	assert(!scaleDataM8To10(0x7E000000u, 0x00800000u, 98u, out)); // M=0
	assert(!scaleDataM8To10(0x7E5EA9C1u, 0x00000000u, 98u, out)); // N=0
	assert(!scaleDataM8To10(0x7E800000u, 0x00800000u, 98u, out)); // M==N
}

static void testAdmissionExhaustive() {
	const AdmissionInput base = makeMatebookGoldenInput();
	Plan plan = {};

	// Golden vector succeeds with exact expected target registers
	assert(evaluateAdmission(base, plan));
	assert(plan.reason == Reason::Ok);
	assert(plan.lanes == 4u);
	assert(plan.targetDdiFuncCtl == 0x8A100006u);
	assert(plan.targetMsaMisc == 0x00000041u);
	assert(plan.targetPipeMisc == 0x01000020u); // GOP bit 24 preserved, BPC_10, dither=0
	assert(plan.targetDataM == 0x7E765431u);
	assert(plan.targetDataN == 0x00800000u);
	assert(plan.saved.valid && plan.saved.ddiFuncCtl == 0x8A000006u && plan.saved.dataM == 0x7E5EA9C1u);

	auto expectReject = [&](AdmissionInput in, Reason expected) {
		Plan p = {};
		assert(!evaluateAdmission(in, p));
		assert(p.reason == expected);
		assert(reasonName(expected) != nullptr && std::strcmp(reasonName(expected), "unknown") != 0);
	};

	{ auto in = base; in.optIn = false;          expectReject(in, Reason::BootDisabled); }
	{ auto in = base; in.rolledBack = true;      expectReject(in, Reason::RollbackLocked); }
	{ auto in = base; in.isUma = false;          expectReject(in, Reason::NotUma); }          // BMG dGPU rejected
	{ auto in = base; in.isInternal = false;     expectReject(in, Reason::NotInternal); }     // external monitor rejected
	{ auto in = base; in.pipe = 1;               expectReject(in, Reason::NotPipeA); }        // Pipe B USB-C DP-Alt rejected
	{ auto in = base; in.live = false;           expectReject(in, Reason::NotLive); }
	{ auto in = base; in.transconf = 0u;         expectReject(in, Reason::NotLive); }
	{ auto in = base; in.dscActive = true;       expectReject(in, Reason::DscActive); }
	{ auto in = base; in.vrrActive = true;       expectReject(in, Reason::VrrActive); }
	{ auto in = base; in.psrActive = true;       expectReject(in, Reason::PsrActive); }
	{ auto in = base; in.fbcActive = true;       expectReject(in, Reason::FbcActive); }
	{ auto in = base; in.dcStatesOn = true;      expectReject(in, Reason::DcStatesOn); }
	{ auto in = base; in.extraPlanesOn = true;   expectReject(in, Reason::ExtraPlanesOn); }
	{ auto in = base; in.edidBpc = 8u;           expectReject(in, Reason::PanelBelow10Bpc); } // 8-bit panel rejected
	{ auto in = base; in.edidBpc = 0u;           expectReject(in, Reason::PanelBelow10Bpc); }
	{ auto in = base; in.ddiFuncCtl = 0x92000006u; expectReject(in, Reason::NotEdpSst); }     // DDI B, not DDI A
	{ auto in = base; in.ddiFuncCtl = 0x88000006u; expectReject(in, Reason::NotEdpSst); }     // HDMI mode, not DP SST
	{ auto in = base; in.ddiFuncCtl = 0x8A000004u; expectReject(in, Reason::InvalidLanes); }  // 3 lanes invalid
	{ auto in = base; in.dpcdMaxLanes = 2u;      expectReject(in, Reason::InvalidLanes); }    // 4 lanes > dpcd max 2
	{ auto in = base; in.ddiFuncCtl = 0x8A200006u; expectReject(in, Reason::Not8Bpc); }       // 6-bpc
	{ auto in = base; in.ddiFuncCtl = 0x8A300006u; expectReject(in, Reason::Not8Bpc); }       // 12-bpc
	{ auto in = base; in.msaMisc = 0x00000023u;  expectReject(in, Reason::MsaMismatch); }     // non-RGB MSA
	{ auto in = base; in.msaMisc = 0x00000041u;  expectReject(in, Reason::MsaMismatch); }     // 10-bpc MSA on 8-bpc DDI
	{ auto in = base; in.dataM = 0x7E000000u;    expectReject(in, Reason::InvalidDataMN); }
	{ auto in = base; in.dataM = 0x7E700000u;    expectReject(in, Reason::LinkBwExceeded); }  // 87.5% * 1.25 > 100%

	// Already 10-bpc RGB -> accepted as Already10Bpc (no transcoder cycle required)
	{
		auto in = base;
		in.ddiFuncCtl = 0x8A100006u;
		in.msaMisc    = 0x00000041u;
		in.pipeMisc   = 0x01000030u; // stale dither=1 must be cleaned to 0x01000020
		{ auto bad = in; bad.dataM = 0; expectReject(bad, Reason::InvalidDataMN); }
		{ auto bad = in; bad.dataN = 0; expectReject(bad, Reason::InvalidDataMN); }
		{ auto bad = in; bad.transconf = kEnable; expectReject(bad, Reason::NotLive); }
		Plan p = {};
		assert(evaluateAdmission(in, p));
		assert(p.reason == Reason::Already10Bpc);
		assert(p.targetPipeMisc == 0x01000020u);
	}

	// GOP Fixed-RR VRR TG admission vs dynamic VRR rejection
	{
		const AdmissionInput fixedVrr = makeMatebookFixedVrrInput();
		Plan p = {};
		assert(evaluateAdmission(fixedVrr, p));
		assert(p.reason == Reason::Ok);
		assert(p.saved.valid && p.saved.vrrWasOn);
		assert(p.saved.vrrCtl == 0xA000007Fu);
		assert(p.saved.vrrVmin == 2047u && p.saved.vrrVmax == 2047u && p.saved.vrrFlipline == 2047u);
		assert(p.saved.transPush == 0x80000000u);

		// expectedVt=0 skips exact VT match when VMIN==VMAX==FLIPLINE
		auto noVt = fixedVrr; noVt.expectedVt = 0u;
		assert(evaluateAdmission(noVt, p) && p.reason == Reason::Ok && p.saved.vrrWasOn);

		// Legacy TG (bit 31 clear) admitted with vrrWasOn == false
		auto legacy = fixedVrr; legacy.vrrCtl = 0x2000007Fu; legacy.transPush = 0u;
		assert(evaluateAdmission(legacy, p) && p.reason == Reason::Ok && !p.saved.vrrWasOn);

		// Dynamic VRR or mismatched/corrupt VRR registers MUST be rejected as VrrActive
		{ auto in = fixedVrr; in.vrrActive = true;         expectReject(in, Reason::VrrActive); }
		{ auto in = fixedVrr; in.vrrVmax = 5118u;          expectReject(in, Reason::VrrActive); }
		{ auto in = fixedVrr; in.vrrFlipline = 2048u;      expectReject(in, Reason::VrrActive); }
		{ auto in = fixedVrr; in.vrrVmin = 2046u; in.vrrVmax = 2046u; in.vrrFlipline = 2046u;
		  expectReject(in, Reason::VrrActive); } // != expectedVt - 1
		{ auto in = fixedVrr; in.vrrCtl = 0xFFFFFFFFu;     expectReject(in, Reason::VrrActive); }
		{ auto in = fixedVrr; in.transPush = 0xFFFFFFFFu;  expectReject(in, Reason::VrrActive); }
		{ auto in = fixedVrr; in.expectedVt = 0u; in.vrrVmin = in.vrrVmax = in.vrrFlipline = 0xFFFFFFFFu;
		  expectReject(in, Reason::VrrActive); }
	}
}

struct MockHw {
	std::unordered_map<uint32_t, uint32_t> regs;
	struct Write { uint32_t reg, val; };
	std::vector<Write> writes;
	struct Wait { uint32_t reg, mask, val; int afterWriteIdx; };
	std::vector<Wait> waits;

	bool failPlaneOffVblank = false;
	bool failVrrOffWait     = false;
	bool failTransOffWait   = false;
	bool failTransOnWait    = false;
	bool stallFrames        = false;
	bool injectUnderrun     = false;
	bool irqAck = false;
	uint32_t under = 7;
	FifoSample sampleFifo(bool begin) {
		if (begin) wr(kRegDePipeIir, kPipeFifoUnderrun);
		return {rd(kRegDePipeIir), under};
	}
	bool dropDpcd           = false;
	bool corruptDataMRead   = false;
	bool dropTransStatePost = false;

	MockHw() {
		regs[kRegTransconf]       = 0xC0000000u;
		regs[kRegTransDdiFunc]    = 0x8A000006u;
		regs[kRegTransMsaMisc]    = 0x00000021u;
		regs[kRegTransVrrCtl]     = 0x2000007Fu; // legacy fixed-RR TG (ENABLE=0)
		regs[kRegTransVrrVmin]    = 2047u;
		regs[kRegTransVrrVmax]    = 2047u;
		regs[kRegTransVrrFlipline]= 2047u;
		regs[kRegTransVrrStatus]  = 0x80600000u; // VRR_EN_LIVE (bit 27) = 0
		regs[kRegTransPush]       = 0x00000000u;
		regs[kRegPipeMisc]        = 0x01000010u;
		regs[kRegTransDataM1]     = 0x7E5EA9C1u;
		regs[kRegTransDataN1]     = 0x00800000u;
		regs[kRegPlaneCtl1]       = 0x82001408u; // enabled, Tile4, XRGB2101010
		regs[kRegPlaneSurf1]      = 0x00100000u;
		regs[kRegCurCntr]         = 0x00000000u;
		regs[kRegCurPos]          = 0x00000000u;
		regs[kRegCurBase]         = 0x00200000u;
		regs[kRegFrmCount]        = 1000u;
		regs[kRegDePipeIir]       = 0u;
	}

	void enableGopFixedVrrTg() {
		regs[kRegTransVrrCtl]      = 0xA000007Fu;
		regs[kRegTransVrrVmin]     = 2047u;
		regs[kRegTransVrrVmax]     = 2047u;
		regs[kRegTransVrrFlipline] = 2047u;
		regs[kRegTransVrrStatus]   = 0x88600000u; // bit 27 (VRR_EN_LIVE) + bit 31 (VMAX_REACHED)
		regs[kRegTransPush]        = 0x80000000u; // TRANS_PUSH_EN
	}

	uint32_t rd(uint32_t r) {
		uint32_t v = regs[r];
		if (r == kRegTransDataM1 && corruptDataMRead && v == 0x7E765431u) return 0x7E5EA9C1u;
		if (r == kRegTransconf && dropTransStatePost && (v & kEnable)) return v & ~kTransconfState;
		return v;
	}

	void wr(uint32_t r, uint32_t v) {
		writes.push_back({r, v});
		if (r == kRegDePipeIir) {
			regs[r] &= ~v; // W1C
			return;
		}
		if (r == kRegTransVrrCtl) {
			regs[r] = v;
			if ((v & kEnable) == 0u) {
				if (!failVrrOffWait) regs[kRegTransVrrStatus] &= ~kVrrStatusEnLive;
			} else if (regs[kRegTransconf] & kTransconfState) {
				regs[kRegTransVrrStatus] |= kVrrStatusEnLive;
			}
			return;
		}
		if (r == kRegTransPush) {
			// Hardware self-clears TRANS_PUSH_SEND (bit 30) once latched.
			regs[r] = v & ~kTransPushSend;
			return;
		}
		if (r == kRegTransconf) {
			// Hardware reflects TRANSCONF_STATE bit 30 to match bit 31 unless wait failure is injected.
			if ((v & kEnable) == 0u) {
				regs[r] = failTransOffWait ? (v | kTransconfState) : (v & ~kTransconfState);
			} else {
				regs[r] = failTransOnWait ? (v & ~kTransconfState) : (v | kTransconfState);
			}
			return;
		}
		regs[r] = v;
	}

	bool waitBits(uint32_t r, uint32_t mask, uint32_t val, uint32_t /*us*/) {
		waits.push_back({r, mask, val, (int)writes.size() - 1});
		return (regs[r] & mask) == val;
	}

	bool waitVblank(uint32_t /*ms*/) {
		if (failPlaneOffVblank) {
			failPlaneOffVblank = false;
			return false;
		}
		if (!stallFrames && (regs[kRegTransconf] & kTransconfState)) {
			++regs[kRegFrmCount];
		}
		if (injectUnderrun && (regs[kRegTransDdiFunc] & kFuncBpcMask) == kFuncBpc10) {
			regs[kRegDePipeIir] |= kPipeFifoUnderrun;
			if (irqAck) {
				++under;
				wr(kRegDePipeIir, kPipeFifoUnderrun);
			}
		}
		return true;
	}

	bool checkDpcd(uint32_t lanes) const {
		if (dropDpcd) return false;
		const uint8_t ok[3] = {0x77u, 0x77u, 0x01u};
		return dpcdLinkOk(ok, lanes);
	}
};

static int findWriteIdx(const std::vector<MockHw::Write> &w, uint32_t reg, uint32_t mask, uint32_t val, int after = -1) {
	for (int i = after + 1; i < (int)w.size(); ++i) {
		if (w[i].reg == reg && (w[i].val & mask) == val) return i;
	}
	return -1;
}

static void testBspecSequenceHappyPathAndWake() {
	MockHw hw;
	// Enable HW cursor as well so we verify cursor disable & restore across switch
	hw.regs[kRegCurCntr] = 0x10000027u;
	hw.regs[kRegCurPos]  = 0x01200080u;
	hw.regs[kRegCurBase] = 0x00400000u;

	State st = {};
	const AdmissionInput in = makeMatebookGoldenInput();
	assert(applyBpc10(st, in, true,
		[&](uint32_t r) { return hw.rd(r); },
		[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
		[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
		[&](uint32_t ms) { return hw.waitVblank(ms); },
		[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));

	assert(st.active && !st.rolledBack && !st.settled);
	assert(st.reason == Reason::Ok && st.attempts == 1u && st.rollbacks == 0u);
	assert(hw.regs[kRegTransconf]    == 0xC0000000u);
	assert(hw.regs[kRegTransDdiFunc] == 0x8A100006u);
	assert(hw.regs[kRegTransMsaMisc] == 0x00000041u);
	assert(hw.regs[kRegPipeMisc]     == 0x01000020u); // BPC_10, dither=0
	assert(hw.regs[kRegTransDataM1]  == 0x7E765431u);
	assert(hw.regs[kRegTransDataN1]  == 0x00800000u);
	assert(hw.regs[kRegPlaneCtl1]    == 0x82001408u);
	assert(hw.regs[kRegCurCntr]      == 0x10000027u);
	assert(hw.regs[kRegCurPos]       == 0x01200080u);
	assert(hw.regs[kRegCurBase]      == 0x00400000u);

	// Verify strict BSpec ordering:
	//   cur off -> plane off -> transconf off -> ddi func off -> pipe_misc/data_m/msa -> ddi func on (10bpc)
	//   -> transconf on -> plane on -> cur on -> W1C IIR
	const int iCurOff   = findWriteIdx(hw.writes, kRegCurCntr, ~0u, 0u);
	const int iPlaneOff = findWriteIdx(hw.writes, kRegPlaneCtl1, kEnable, 0u);
	const int iTransOff = findWriteIdx(hw.writes, kRegTransconf, kEnable, 0u);
	const int iFuncOff  = findWriteIdx(hw.writes, kRegTransDdiFunc, kEnable, 0u);
	const int iPipeMisc = findWriteIdx(hw.writes, kRegPipeMisc, ~0u, 0x01000020u);
	const int iDataM    = findWriteIdx(hw.writes, kRegTransDataM1, ~0u, 0x7E765431u);
	const int iMsa      = findWriteIdx(hw.writes, kRegTransMsaMisc, ~0u, 0x00000041u);
	const int iFuncOn   = findWriteIdx(hw.writes, kRegTransDdiFunc, kEnable | kFuncBpcMask, kEnable | kFuncBpc10);
	const int iTransOn  = findWriteIdx(hw.writes, kRegTransconf, kEnable, kEnable, iTransOff);
	const int iPlaneOn  = findWriteIdx(hw.writes, kRegPlaneCtl1, kEnable, kEnable, iPlaneOff);
	const int iCurOn    = findWriteIdx(hw.writes, kRegCurCntr, ~0u, 0x10000027u, iCurOff);
	const int iIirClr   = findWriteIdx(hw.writes, kRegDePipeIir, ~0u, kPipeFifoUnderrun, iTransOn);
	assert(iCurOff >= 0 && iPlaneOff > iCurOff && iTransOff > iPlaneOff && iFuncOff > iTransOff);
	assert(iPipeMisc > iFuncOff && iDataM > iPipeMisc && iMsa > iDataM && iFuncOn > iMsa);
	assert(iTransOn > iFuncOn && iPlaneOn > iTransOn && iCurOn > iPlaneOn && iIirClr > iCurOn);

	// Settle after 600 frames without underrun
	assert(!st.observeRuntime(st.activeSinceFrame + 599u, false) && !st.settled);
	assert(!st.observeRuntime(st.activeSinceFrame + 600u, false) && st.settled);
	assert(!st.observeRuntime(st.activeSinceFrame + 700u, true)); // post-settle ignored by startup guard

	// Sleep/wake case 1: firmware preserves 10-bpc link -> Already10Bpc without transcoder off
	hw.writes.clear();
	hw.regs[kRegPipeMisc] = 0x01000030u; // stale dither=1
	AdmissionInput wake10 = in;
	wake10.ddiFuncCtl = hw.regs[kRegTransDdiFunc];
	wake10.msaMisc    = hw.regs[kRegTransMsaMisc];
	wake10.pipeMisc   = hw.regs[kRegPipeMisc];
	wake10.dataM      = hw.regs[kRegTransDataM1];
	assert(applyBpc10(st, wake10, true,
		[&](uint32_t r) { return hw.rd(r); },
		[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
		[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
		[&](uint32_t ms) { return hw.waitVblank(ms); },
		[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));
	assert(st.active && !st.settled && st.underBase == hw.under && st.attempts == 1u && hw.regs[kRegPipeMisc] == 0x01000020u);
	assert(findWriteIdx(hw.writes, kRegTransconf, kEnable, 0u) == -1); // no transcoder bounce

	// Sleep/wake case 2: firmware resets link to GOP 8-bpc -> cleanly re-applies 10-bpc
	hw.regs[kRegTransDdiFunc] = 0x8A000006u;
	hw.regs[kRegTransMsaMisc] = 0x00000021u;
	hw.regs[kRegPipeMisc]     = 0x01000010u;
	hw.regs[kRegTransDataM1]  = 0x7E5EA9C1u;
	assert(applyBpc10(st, in, true,
		[&](uint32_t r) { return hw.rd(r); },
		[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
		[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
		[&](uint32_t ms) { return hw.waitVblank(ms); },
		[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));
	assert(st.active && st.attempts == 2u && st.rollbacks == 0u);
	assert(hw.regs[kRegTransDdiFunc] == 0x8A100006u && hw.regs[kRegTransDataM1] == 0x7E765431u);
}

static void testFaultInjectionAndAtomicRollback() {
	const AdmissionInput in = makeMatebookGoldenInput();

	auto runFaultCase = [&](auto configure, Reason expectReason, bool planeWide) {
		MockHw hw;
		hw.regs[kRegCurCntr] = 0x10000027u;
		configure(hw);
		State st = {};
		const bool ok = applyBpc10(st, in, planeWide,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) {
				// For TransOnTimeout, fail the first enable (10-bpc) then let rollback enable (8-bpc) succeed.
				const bool res = hw.waitBits(r, m, v, us);
				if (!res && r == kRegTransconf && v == kTransconfState && hw.failTransOnWait) {
					hw.failTransOnWait = false;
				}
				return res;
			},
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); });

		assert(!ok);
		assert(!st.active && st.rolledBack && !st.settled);
		assert(st.reason == expectReason && st.rollbacks == 1u);
		// Every failure mode must leave the display live on GOP 8-bpc with planes + cursor restored.
		assert((hw.regs[kRegTransconf] & kEnable) != 0u);
		assert(hw.regs[kRegTransDdiFunc] == 0x8A000006u);
		assert(hw.regs[kRegTransMsaMisc] == 0x00000021u);
		assert(hw.regs[kRegTransDataM1]  == 0x7E5EA9C1u);
		assert(hw.regs[kRegTransDataN1]  == 0x00800000u);
		assert(hw.regs[kRegPlaneCtl1]    == 0x82001408u);
		assert(hw.regs[kRegCurCntr]      == 0x10000027u);
		if (expectReason != Reason::PlaneOffTimeout && expectReason != Reason::TransOffTimeout) {
			const uint32_t expectMisc = planeWide ? 0x01000010u : 0x01000000u;
			assert(hw.regs[kRegPipeMisc] == expectMisc);
		}

		// Once rolled back, wake/re-apply must remain locked out (RollbackLocked)
		assert(!applyBpc10(st, in, planeWide,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));
		assert(st.reason == Reason::RollbackLocked && st.rollbacks == 1u);
	};

	runFaultCase([](MockHw &hw) { hw.failPlaneOffVblank = true; }, Reason::PlaneOffTimeout, true);
	runFaultCase([](MockHw &hw) { hw.failTransOffWait   = true; }, Reason::TransOffTimeout, true);
	runFaultCase([](MockHw &hw) { hw.failTransOnWait    = true; }, Reason::TransOnTimeout, true);
	runFaultCase([](MockHw &hw) { hw.dropTransStatePost = true; }, Reason::VerifyTransOff, true);
	runFaultCase([](MockHw &hw) { hw.corruptDataMRead   = true; }, Reason::VerifyRegMismatch, true);
	runFaultCase([](MockHw &hw) { hw.stallFrames        = true; }, Reason::VerifyFrameStall, true);
	runFaultCase([](MockHw &hw) { hw.injectUnderrun     = true; }, Reason::VerifyUnderrun, true);
	runFaultCase([](MockHw &hw) { hw.injectUnderrun = hw.irqAck = true; }, Reason::VerifyUnderrun, true);
	runFaultCase([](MockHw &hw) { hw.injectUnderrun     = true; }, Reason::VerifyUnderrun, false); // 8-bit plane -> dither=0
	runFaultCase([](MockHw &hw) { hw.dropDpcd           = true; }, Reason::VerifyDpcdLost, false);

	// Runtime FIFO underrun during the 600-frame settle window -> immediate atomic rollback
	MockHw hw;
	State st = {};
	assert(applyBpc10(st, in, false,
		[&](uint32_t r) { return hw.rd(r); },
		[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
		[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
		[&](uint32_t ms) { return hw.waitVblank(ms); },
		[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));
	assert(st.active && !st.settled);
	assert(st.observeRuntime(st.activeSinceFrame + 120u, true));
	assert(rollbackBpc10(st, Reason::RuntimeUnderrun, false,
		[&](uint32_t r) { return hw.rd(r); },
		[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
		[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
		[&](uint32_t ms) { return hw.waitVblank(ms); }));
	assert(!st.active && st.rolledBack && st.reason == Reason::RuntimeUnderrun && st.rollbacks == 1u);
	assert(hw.regs[kRegTransDdiFunc] == 0x8A000006u);
	assert(hw.regs[kRegTransMsaMisc] == 0x00000021u);
	assert(hw.regs[kRegTransDataM1]  == 0x7E5EA9C1u);
	assert(hw.regs[kRegPipeMisc]     == 0x01000000u); // planeWide=false -> dither=0 on 8-bpc link
	assert(hw.regs[kRegPlaneCtl1]    == 0x82001408u);
}

static void testManagedCursorNeverReplaysSnapshot() {
	for (bool fault : {false, true}) {
		MockHw hw;
		// The old enabled value can still read back before the park latches.
		hw.regs[kRegCurCntr] = 0x10000027u;
		hw.dropDpcd = fault;
		State st = {};
		st.cursorManaged = true;
		const bool ok = applyBpc10(st, makeMatebookGoldenInput(), true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); });
		assert(ok != fault && hw.rd(kRegCurCntr) == 0);
		assert(findWriteIdx(hw.writes, kRegCurPos, 0, 0) == -1);
		assert(findWriteIdx(hw.writes, kRegCurCntr, ~0u, 0x10000027u) == -1);
	}
}

static void testRollbackTimeouts() {
	for (unsigned stage = 0; stage < 5; ++stage) {
		MockHw hw;
		hw.enableGopFixedVrrTg();
		State st = {};
		Plan p = {};
		assert(evaluateAdmission(makeMatebookGoldenInput(), p));
		st.saved = p.saved;
		st.saved.vrrWasOn = true;
		st.saved.vrrCtl = hw.rd(kRegTransVrrCtl);
		st.active = true;
		hw.failPlaneOffVblank = stage == 0;
		hw.failVrrOffWait = stage == 1;
		hw.failTransOffWait = stage == 2;
		hw.failTransOnWait = stage == 3;
		assert(!rollbackBpc10(st, Reason::RuntimeUnderrun, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) {
				if (stage == 4 && r == kRegTransVrrStatus && v == kVrrStatusEnLive) return false;
				return hw.waitBits(r, m, v, us);
			}, [&](uint32_t ms) { return hw.waitVblank(ms); }));
		assert(!st.active && st.rolledBack && st.reason == Reason::RollbackFailed);
		if (stage <= 1) assert(findWriteIdx(hw.writes, kRegTransconf, 0, 0) < 0);
		if (stage <= 2) {
			for (auto r : {kRegTransDdiFunc, kRegTransDataM1, kRegTransDataN1, kRegTransMsaMisc})
				assert(findWriteIdx(hw.writes, r, 0, 0) < 0);
		}
	}
}

static void testInheritedLink() {
	for (unsigned fault = 0; fault < 5; ++fault) {
		MockHw hw;
		auto in = makeMatebookGoldenInput();
		in.ddiFuncCtl = hw.regs[kRegTransDdiFunc] = 0x8A100006u;
		in.msaMisc = hw.regs[kRegTransMsaMisc] = 0x41u;
		in.dataM = hw.regs[kRegTransDataM1] = 0x7E765431u;
		hw.dropDpcd = fault == 1;
		hw.stallFrames = fault == 2;
		hw.dropTransStatePost = fault == 3;
		if (fault == 4) ++hw.regs[kRegTransDataN1];
		State st = {};
		const bool ok = applyBpc10(st, in, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); });
		assert(ok == (fault == 0) && st.active == ok && !st.settled && !st.saved.valid);
		const Reason expected[] = {Reason::RollbackUnavailable, Reason::VerifyDpcdLost, Reason::VerifyFrameStall,
		                           Reason::VerifyTransOff, Reason::VerifyRegMismatch};
		assert(st.reason == expected[fault] && st.rollbacks == 0);
		assert(findWriteIdx(hw.writes, kRegTransDdiFunc, 0, 0) < 0);
		assert(findWriteIdx(hw.writes, kRegTransconf, 0, 0) < 0);
		assert(findWriteIdx(hw.writes, kRegPlaneCtl1, 0, 0) < 0);
		assert(findWriteIdx(hw.writes, kRegPlaneSurf1, 0, 0) < 0);
	}
}

static void testSuspendBlankedWakeAndUnblankReapply() {
	const AdmissionInput in = makeMatebookGoldenInput();
	MockHw hw;
	State st = {};

	auto runApply = [&](const AdmissionInput &adm) {
		return applyBpc10(st, adm, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); });
	};

	// 1. Reach active + settled 10-bpc before sleep
	assert(runApply(in));
	assert(!st.observeRuntime(st.activeSinceFrame + kSettleFrames, false));
	assert(st.active && st.settled && !st.rolledBack && st.attempts == 1u);
	// When active and hardware is still 10-bpc, unblank is a zero-overhead no-op
	assert(!st.needsUnblankReapply(hw.regs[kRegTransDdiFunc]));

	// 2. System S0ix/D3cold suspend clears active/settled, preserves optIn & rolledBack=false
	st.onSuspend();
	assert(!st.active && !st.settled && st.optIn && !st.rolledBack && st.rollbacks == 0u);

	// 3. Firmware resets eDP link to GOP 8-bpc during sleep; resumeDisplay runs while blanked -> skips
	hw.regs[kRegTransDdiFunc] = 0x8A000006u;
	hw.regs[kRegTransMsaMisc] = 0x00000021u;
	hw.regs[kRegPipeMisc]     = 0x01000010u;
	hw.regs[kRegTransDataM1]  = 0x7E5EA9C1u;
	const bool blankedAtResume = true;
	if (!blankedAtResume) assert(runApply(in));
	assert(!st.active);

	// 4. WindowServer calls blank(false) -> needsUnblankReapply() MUST trigger re-apply
	assert(st.needsUnblankReapply(hw.regs[kRegTransDdiFunc]));
	assert(runApply(in));
	assert(st.active && !st.settled && st.attempts == 2u);
	assert(hw.regs[kRegTransDdiFunc] == 0x8A100006u);
	assert(hw.regs[kRegTransMsaMisc] == 0x00000041u);
	assert(hw.regs[kRegPipeMisc]     == 0x01000020u);
	assert(hw.regs[kRegTransDataM1]  == 0x7E765431u);

	// 5. DPMS cycle without full system suspend where hardware reverted to 8-bpc -> still re-applies
	hw.regs[kRegTransDdiFunc] = 0x8A000006u;
	hw.regs[kRegTransMsaMisc] = 0x00000021u;
	hw.regs[kRegPipeMisc]     = 0x01000010u;
	hw.regs[kRegTransDataM1]  = 0x7E5EA9C1u;
	assert(st.active && st.needsUnblankReapply(hw.regs[kRegTransDdiFunc]));
	assert(runApply(in));
	assert(st.active && st.attempts == 3u && hw.regs[kRegTransDdiFunc] == 0x8A100006u);

	// 6. Rolled-back state MUST remain locked out across suspend + unblank
	assert(rollbackBpc10(st, Reason::RuntimeUnderrun, true,
		[&](uint32_t r) { return hw.rd(r); },
		[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
		[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
		[&](uint32_t ms) { return hw.waitVblank(ms); }));
	assert(st.rolledBack && st.rollbacks == 1u);
	st.onSuspend();
	assert(!st.active && !st.settled && st.rolledBack && st.rollbacks == 1u);
	assert(!st.needsUnblankReapply(hw.regs[kRegTransDdiFunc]));
}

static void testGopFixedRrVrrTgUpgradeTimeoutAndRollback() {
	const AdmissionInput in = makeMatebookFixedVrrInput();

	// 1. Happy path: GOP Fixed-RR VRR TG admitted -> strict BSpec teardown (VRR TG off -> wait
	//    VRR_EN_LIVE bit 27 clear -> TRANS_PUSH clear -> TRANSCONF off -> DDI/DATA_M/MSA 10-bpc ->
	//    fixed-RR VRR timings -> TRANSCONF on -> planes on) -> 10-bpc active in Legacy Fixed-RR TG.
	{
		MockHw hw;
		hw.enableGopFixedVrrTg();
		hw.regs[kRegCurCntr] = 0x10000027u;
		State st = {};
		assert(applyBpc10(st, in, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));

		assert(st.active && !st.rolledBack && st.reason == Reason::Ok && st.saved.vrrWasOn);
		assert(hw.regs[kRegTransDdiFunc] == 0x8A100006u);
		assert(hw.regs[kRegTransMsaMisc] == 0x00000041u);
		assert(hw.regs[kRegPipeMisc]     == 0x01000020u);
		assert(hw.regs[kRegTransDataM1]  == 0x7E765431u);
		assert(hw.regs[kRegTransVrrCtl]  == 0x2000007Fu); // ENABLE cleared, guardband+flipline preserved
		assert(hw.regs[kRegTransPush]    == 0x00000000u); // PUSH_EN cleared
		assert((hw.regs[kRegTransVrrStatus] & kVrrStatusEnLive) == 0u);
		assert(hw.regs[kRegTransVrrVmin] == 2047u && hw.regs[kRegTransVrrVmax] == 2047u &&
		       hw.regs[kRegTransVrrFlipline] == 2047u);

		const int iPlaneOff = findWriteIdx(hw.writes, kRegPlaneCtl1, kEnable, 0u);
		const int iVrrOff   = findWriteIdx(hw.writes, kRegTransVrrCtl, kEnable, 0u);
		const int iPushOff  = findWriteIdx(hw.writes, kRegTransPush, kTransPushEn | kTransPushSend, 0u);
		const int iTransOff = findWriteIdx(hw.writes, kRegTransconf, kEnable, 0u);
		const int iFuncOff  = findWriteIdx(hw.writes, kRegTransDdiFunc, kEnable, 0u);
		const int iFuncOn   = findWriteIdx(hw.writes, kRegTransDdiFunc, kEnable | kFuncBpcMask, kEnable | kFuncBpc10);
		const int iVrrTiming = findWriteIdx(hw.writes, kRegTransVrrCtl, ~0u, 0x2000007Fu, iFuncOn);
		const int iTransOn  = findWriteIdx(hw.writes, kRegTransconf, kEnable, kEnable, iTransOff);
		const int iPlaneOn  = findWriteIdx(hw.writes, kRegPlaneCtl1, kEnable, kEnable, iPlaneOff);
		assert(iPlaneOff >= 0 && iVrrOff > iPlaneOff && iPushOff > iVrrOff && iTransOff > iPushOff);
		assert(iFuncOff > iTransOff && iFuncOn > iFuncOff && iVrrTiming > iFuncOn && iTransOn > iVrrTiming);
		assert(iPlaneOn > iTransOn);

		// Verify VRR_STATUS_VRR_EN_LIVE (bit 27) was polled clear BETWEEN VRR_CTL off and TRANS_PUSH off.
		bool sawVrrClearWait = false;
		for (const auto &w : hw.waits) {
			if (w.reg == kRegTransVrrStatus && w.mask == kVrrStatusEnLive && w.val == 0u &&
			    w.afterWriteIdx >= iVrrOff && w.afterWriteIdx < iPushOff) {
				sawVrrClearWait = true;
			}
		}
		assert(sawVrrClearWait);
	}

	// 2. VRR_STATUS_VRR_EN_LIVE timeout: MUST NEVER touch TRANSCONF or TRANS_DDI_FUNC_CTL,
	//    restores TRANS_PUSH + TRANS_VRR_CTL + planes, sets Reason::VrrOffTimeout + rolledBack=true.
	{
		MockHw hw;
		hw.enableGopFixedVrrTg();
		hw.regs[kRegCurCntr] = 0x10000027u;
		hw.failVrrOffWait = true;
		State st = {};
		assert(!applyBpc10(st, in, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));

		assert(!st.active && st.rolledBack && st.reason == Reason::VrrOffTimeout && st.rollbacks == 1u);
		assert(findWriteIdx(hw.writes, kRegTransconf, 0u, 0u) == -1);
		assert(findWriteIdx(hw.writes, kRegTransDdiFunc, 0u, 0u) == -1);
		assert(hw.regs[kRegTransVrrCtl]  == 0xA000007Fu);
		assert(hw.regs[kRegTransPush]    == 0x80000000u);
		assert(hw.regs[kRegPlaneCtl1]    == 0x82001408u);
		assert(hw.regs[kRegCurCntr]      == 0x10000027u);
		assert(hw.regs[kRegTransDdiFunc] == 0x8A000006u);

		// Locked out after VrrOffTimeout
		hw.failVrrOffWait = false;
		assert(!applyBpc10(st, in, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));
		assert(st.reason == Reason::RollbackLocked && st.rollbacks == 1u);
	}

	// 3. Faults after VRR TG disable (TransOffTimeout, TransOnTimeout, VerifyUnderrun, VerifyDpcdLost)
	//    must atomically restore BOTH 8-bpc GOP registers AND GOP Fixed-RR VRR TG.
	auto runGopVrrFault = [&](auto configure, Reason expectReason) {
		MockHw hw;
		hw.enableGopFixedVrrTg();
		hw.regs[kRegCurCntr] = 0x10000027u;
		configure(hw);
		State st = {};
		const bool ok = applyBpc10(st, in, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) {
				const bool res = hw.waitBits(r, m, v, us);
				if (!res && r == kRegTransconf && v == kTransconfState && hw.failTransOnWait) {
					hw.failTransOnWait = false;
				}
				return res;
			},
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); });

		assert(!ok && !st.active && st.rolledBack && st.reason == expectReason && st.rollbacks == 1u);
		assert((hw.regs[kRegTransconf] & (kEnable | kTransconfState)) == (kEnable | kTransconfState));
		assert(hw.regs[kRegTransDdiFunc]    == 0x8A000006u);
		assert(hw.regs[kRegTransMsaMisc]    == 0x00000021u);
		assert(hw.regs[kRegTransDataM1]     == 0x7E5EA9C1u);
		assert(hw.regs[kRegTransDataN1]     == 0x00800000u);
		assert(hw.regs[kRegTransVrrCtl]     == 0xA000007Fu);
		assert(hw.regs[kRegTransVrrVmin]    == 2047u);
		assert(hw.regs[kRegTransVrrVmax]    == 2047u);
		assert(hw.regs[kRegTransVrrFlipline]== 2047u);
		assert(hw.regs[kRegTransPush]       == 0x80000000u);
		assert((hw.regs[kRegTransVrrStatus] & kVrrStatusEnLive) != 0u);
		assert(hw.regs[kRegPlaneCtl1]       == 0x82001408u);
		assert(hw.regs[kRegCurCntr]         == 0x10000027u);
	};

	runGopVrrFault([](MockHw &hw) { hw.failTransOffWait = true; }, Reason::TransOffTimeout);
	runGopVrrFault([](MockHw &hw) { hw.failTransOnWait  = true; }, Reason::TransOnTimeout);
	runGopVrrFault([](MockHw &hw) { hw.injectUnderrun   = true; }, Reason::VerifyUnderrun);
	runGopVrrFault([](MockHw &hw) { hw.dropDpcd         = true; }, Reason::VerifyDpcdLost);

	// 4. Runtime rollback when VRR TG is re-enabled live before rollback: rollbackBpc10WithPlanes
	//    disables VRR TG before TRANSCONF off, then restores 8-bpc + GOP Fixed-RR VRR TG.
	{
		MockHw hw;
		hw.enableGopFixedVrrTg();
		State st = {};
		assert(applyBpc10(st, in, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); },
			[&](uint32_t lanes) { return hw.checkDpcd(lanes); }, [&](bool begin) { return hw.sampleFifo(begin); }));
		assert(st.active);

		// Simulate VRR TG active again at the moment runtime rollback fires
		hw.enableGopFixedVrrTg();
		hw.writes.clear();
		hw.waits.clear();
		assert(rollbackBpc10(st, Reason::RuntimeUnderrun, true,
			[&](uint32_t r) { return hw.rd(r); },
			[&](uint32_t r, uint32_t v) { hw.wr(r, v); },
			[&](uint32_t r, uint32_t m, uint32_t v, uint32_t us) { return hw.waitBits(r, m, v, us); },
			[&](uint32_t ms) { return hw.waitVblank(ms); }));

		assert(!st.active && st.rolledBack && st.reason == Reason::RuntimeUnderrun);
		assert(hw.regs[kRegTransDdiFunc] == 0x8A000006u);
		assert(hw.regs[kRegTransVrrCtl]  == 0xA000007Fu);
		assert(hw.regs[kRegTransPush]    == 0x80000000u);
		assert((hw.regs[kRegTransVrrStatus] & kVrrStatusEnLive) != 0u);

		const int iVrrOff   = findWriteIdx(hw.writes, kRegTransVrrCtl, kEnable, 0u);
		const int iPushOff  = findWriteIdx(hw.writes, kRegTransPush, kTransPushEn | kTransPushSend, 0u);
		const int iTransOff = findWriteIdx(hw.writes, kRegTransconf, kEnable, 0u);
		const int iTransOn  = findWriteIdx(hw.writes, kRegTransconf, kEnable, kEnable, iTransOff);
		const int iVrrOn    = findWriteIdx(hw.writes, kRegTransVrrCtl, kEnable, kEnable, iTransOn);
		const int iPlaneOn  = findWriteIdx(hw.writes, kRegPlaneCtl1, kEnable, kEnable, iTransOn);
		assert(iVrrOff >= 0 && iPushOff > iVrrOff && iTransOff > iPushOff);
		assert(iTransOn > iTransOff && iVrrOn > iTransOn && iPlaneOn > iVrrOn);
	}
}

int main() {
	testEdidAndDpcdHelpers();
	testDataMScalingGoldenAndBounds();
	testAdmissionExhaustive();
	testBspecSequenceHappyPathAndWake();
	testFaultInjectionAndAtomicRollback();
	testManagedCursorNeverReplaysSnapshot();
	testRollbackTimeouts();
	testInheritedLink();
	testSuspendBlankedWakeAndUnblankReapply();
	testGopFixedRrVrrTgUpgradeTimeoutAndRollback();
	puts("bpc10_test OK");
	return 0;
}
