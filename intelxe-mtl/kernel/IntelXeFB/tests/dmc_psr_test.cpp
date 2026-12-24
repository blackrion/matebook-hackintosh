// SPDX-License-Identifier: MIT
// Host golden-vector unit tests for Meteor Lake Display 14.00 DMC (IntelXeDmc.hpp),
// EDO142 eDP PSR1/PSR2 (IntelXePsr.hpp), and FrameTrace PsrIdle ABI (IntelXeFrameTrace.h).
#include "../IntelXeDmc.hpp"
#include "../IntelXePsr.hpp"
#include "../IntelXeFrameTrace.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

static void wr32(std::vector<uint8_t> &buf, size_t off, uint32_t v) {
	assert(off + 4 <= buf.size());
	buf[off + 0] = uint8_t(v & 0xFFu);
	buf[off + 1] = uint8_t((v >> 8) & 0xFFu);
	buf[off + 2] = uint8_t((v >> 16) & 0xFFu);
	buf[off + 3] = uint8_t((v >> 24) & 0xFFu);
}

struct SynthSectionSpec {
	uint8_t dmcId;
	uint8_t stepping;
	uint8_t substepping;
	uint32_t project;
	uint32_t startMmio;
	std::vector<uint32_t> payload;
	std::vector<std::pair<uint32_t, uint32_t>> mmios;
};

static std::vector<uint8_t> buildSynthDmc(uint32_t cssVer, const std::vector<SynthSectionSpec> &secs) {
	const size_t phBytes = 400; // 100 dwords, matches real mtl_dmc.bin
	const size_t base = xedmc::kCssHeaderBytes + phBytes;
	std::vector<uint32_t> relDws;
	size_t curOff = base;
	for (const auto &s : secs) {
		relDws.push_back(uint32_t((curOff - base) / 4));
		curOff += xedmc::kDmcHeaderBytes + s.payload.size() * 4;
	}
	std::vector<uint8_t> img(curOff, 0);

	// CSS header (128B)
	wr32(img, 0, xedmc::kCssModuleType);
	wr32(img, 4, xedmc::kCssHeaderDwords);
	wr32(img, 8, xedmc::kCssHeaderVer);
	wr32(img, 20, 0x07E80815u);
	wr32(img, 24, uint32_t(img.size() / 4));
	wr32(img, 88, cssVer);

	// Package header v2
	img[128 + 0] = uint8_t(phBytes / 4);
	img[128 + 1] = xedmc::kPackageHeaderVer;
	wr32(img, 128 + 12, uint32_t(secs.size()));
	for (size_t i = 0; i < secs.size(); ++i) {
		const size_t eOff = 128 + 16 + i * 12;
		img[eOff + 0] = 0;
		img[eOff + 1] = secs[i].dmcId;
		img[eOff + 2] = secs[i].stepping;
		img[eOff + 3] = secs[i].substepping;
		wr32(img, eOff + 4, relDws[i]);
		wr32(img, eOff + 8, 0);
	}

	// DMC v3 sections
	for (size_t i = 0; i < secs.size(); ++i) {
		const auto &s = secs[i];
		const size_t dOff = base + size_t(relDws[i]) * 4;
		wr32(img, dOff + 0, xedmc::kDmcSignature);
		img[dOff + 4] = xedmc::kDmcHeaderDwords;
		img[dOff + 5] = xedmc::kDmcHeaderVer;
		img[dOff + 6] = 0x00;
		img[dOff + 7] = 0x10;
		wr32(img, dOff + 8, s.project);
		wr32(img, dOff + 12, uint32_t(s.payload.size()));
		wr32(img, dOff + 16, 0x00020003u);
		wr32(img, dOff + 20, s.startMmio);
		wr32(img, dOff + 92, uint32_t(s.mmios.size()));
		for (size_t j = 0; j < s.mmios.size(); ++j) {
			wr32(img, dOff + 96 + j * 4, s.mmios[j].first);
			wr32(img, dOff + 176 + j * 4, s.mmios[j].second);
		}
		for (size_t j = 0; j < s.payload.size(); ++j)
			wr32(img, dOff + xedmc::kDmcHeaderBytes + j * 4, s.payload[j]);
	}
	return img;
}

static void testDmcSynthetic() {
	// Verify Display 14.00 28 KB SRAM limits and Wa_16015201720 constants.
	static_assert(xedmc::kMainRamLimit == 0x87000u, "MTL Main DMC SRAM limit is 28 KB");
	static_assert(xedmc::kPipeARamLimit == 0x97000u, "MTL Pipe A DMC SRAM limit is 28 KB");
	static_assert(xedmc::kGen9ClkgateDis0Reg == 0x46530u, "GEN9_CLKGATE_DIS_0");
	static_assert(xedmc::kWa16015201720Mask == ((1u << 15) | (1u << 14)), "Wa_16015201720 mask");
	static_assert(sizeof(xedmc::Section::payloadOff) == sizeof(size_t), "payloadOff must be size_t");

	// Verify Wa_16015201720 RMW behavior.
	{
		uint32_t clkGate = 0x00000011u;
		assert(xedmc::applyWa16015201720(
		    [&](uint32_t r) { assert(r == 0x46530u); return clkGate; },
		    [&](uint32_t r, uint32_t v) { assert(r == 0x46530u); clkGate = v; }));
		assert(clkGate == (0x00000011u | (1u << 15) | (1u << 14)));
		assert(!xedmc::applyWa16015201720(
		    [](uint32_t) { return ~0u; },
		    [](uint32_t, uint32_t) { assert(false); }));
	}

	// 1. Valid Main + Pipe A with stepping priority (exact B0 beats wildcard **).
	const std::vector<SynthSectionSpec> secs = {
		{ xedmc::kDmcIdMain, '*', '*', xedmc::kDmcProjectMtl, 0x80000u,
		  { 0x11111111u, 0x22222222u },
		  { { 0x8F074u, 0x00086FC0u } } },
		{ xedmc::kDmcIdMain, 'B', '0', xedmc::kDmcProjectMtl, 0x80000u,
		  { 0xAAAAAAAAu, 0xBBBBBBBBu, 0xCCCCCCCCu },
		  { { 0x8F074u, 0x00086FC0u }, { 0x8F034u, 0xC003B400u } } },
		{ xedmc::kDmcIdPipeA, '*', '*', xedmc::kDmcProjectMtl, 0x90000u,
		  { 0x55555555u, 0x66666666u },
		  { { 0x5F074u, 0x00096FC0u }, { 0x5F034u, 0xC003DF00u }, { 0x5F038u, 0x4003E000u } } },
	};
	auto img = buildSynthDmc(0x00020017u, secs);

	std::vector<std::pair<uint32_t, uint32_t>> writes;
	xedmc::State st = {};
	assert(xedmc::parseAndLoad(img.data(), img.size(), 'B', '0', st,
	                           [&](uint32_t a, uint32_t v) { writes.emplace_back(a, v); }));
	assert(st.parsed && st.loaded && st.failReason == xedmc::FailReason::None);
	assert(st.versionMajor() == 2 && st.versionMinor() == 23);
	assert(st.mainSize == 12u && st.pipeASize == 8u);
	assert(st.mainHandlers == 2u && st.pipeAHandlers == 3u && st.handlers == 5u);

	// Exact write order:
	//   Main pre-disable 8*(EVT_CTL+EVT_HTP) = 16
	//   Main SRAM = 3
	//   Main handlers = 2 (unmodified)
	//   Pipe A pre-disable 8*(EVT_CTL+EVT_HTP) = 16
	//   Pipe A SRAM = 2
	//   Pipe A handlers = 3 (with EVT_CTL 0x5F034..0x5F050 masked by disable_dmc_evt)
	// Total = 42 writes.
	assert(writes.size() == 42u && st.writesIssued == 42u && st.loads == 1u);

	// Check Main pre-disable slots (0..15)
	for (uint32_t slot = 0; slot < 8u; ++slot) {
		assert(writes[slot * 2u] == std::make_pair(0x8F034u + slot * 4u, 0x00030100u));
		assert(writes[slot * 2u + 1u] == std::make_pair(0x8F004u + slot * 4u, 0u));
	}
	// Check Main SRAM (16..18) and Main handlers (19..20)
	assert(writes[16] == std::make_pair(0x80000u, 0xAAAAAAAAu));
	assert(writes[18] == std::make_pair(0x80008u, 0xCCCCCCCCu));
	assert(writes[19] == std::make_pair(0x8F074u, 0x00086FC0u));
	assert(writes[20] == std::make_pair(0x8F034u, 0xC003B400u));

	// Check Pipe A pre-disable slots (21..36)
	for (uint32_t slot = 0; slot < 8u; ++slot) {
		assert(writes[21u + slot * 2u] == std::make_pair(0x5F034u + slot * 4u, 0x00030100u));
		assert(writes[21u + slot * 2u + 1u] == std::make_pair(0x5F004u + slot * 4u, 0u));
	}
	// Check Pipe A SRAM (37..38) and Pipe A handlers (39..41) with disable_dmc_evt masking!
	assert(writes[37] == std::make_pair(0x90000u, 0x55555555u));
	assert(writes[38] == std::make_pair(0x90004u, 0x66666666u));
	assert(writes[39] == std::make_pair(0x5F074u, 0x00096FC0u)); // SSP_CONFIG untouched
	assert(writes[40] == std::make_pair(0x5F034u, 0x80030100u)); // (0xC003DF00 & 0x80000000) | 0x00030100
	assert(writes[41] == std::make_pair(0x5F038u, 0x00030100u)); // (0x4003E000 & 0x80000000) | 0x00030100

	// Wildcard stepping ('A', '1') falls back to ('*', '*') Main (8 bytes, 1 handler).
	writes.clear();
	xedmc::State stWild = {};
	assert(xedmc::parseAndLoad(img.data(), img.size(), 'A', '1', stWild,
	                           [&](uint32_t a, uint32_t v) { writes.emplace_back(a, v); }));
	assert(stWild.mainSize == 8u && stWild.mainHandlers == 1u && writes[16].second == 0x11111111u);

	// 2. Fail-closed negative vectors: ZERO MMIO writes allowed on any error!
	auto expectFail = [](const std::vector<uint8_t> &bad, xedmc::FailReason want) {
		size_t count = 0;
		xedmc::State s = {};
		assert(!xedmc::parseAndLoad(bad.data(), bad.size(), '*', '*', s,
		                            [&](uint32_t, uint32_t) { ++count; }));
		assert(count == 0u);
		assert(!s.loaded && s.failReason == want && s.failures == 1u);
	};

	// Bad CSS magic
	{
		auto bad = img;
		wr32(bad, 0, 0xDEADBEEFu);
		expectFail(bad, xedmc::FailReason::BadCssMagic);
	}
	// Truncated image (CSS size mismatch)
	{
		auto bad = img;
		bad.resize(bad.size() - 8);
		expectFail(bad, xedmc::FailReason::BadCssSize);
	}
	// Too small
	{
		std::vector<uint8_t> tiny(64, 0);
		expectFail(tiny, xedmc::FailReason::TooSmall);
	}
	// Bad DMC signature
	{
		auto bad = img;
		wr32(bad, 128 + 400, 0x12345678u);
		expectFail(bad, xedmc::FailReason::BadDmcHeader);
	}
	// Wrong Display project ID
	{
		auto badSecs = secs;
		badSecs[0].project = 0x0C00u;
		auto bad = buildSynthDmc(0x00020017u, { badSecs[0] });
		expectFail(bad, xedmc::FailReason::BadProject);
	}
	// Out-of-whitelist handler MMIO (e.g. attempting to write TRANSCONF 0x70008!)
	{
		auto badSecs = secs;
		badSecs[0].mmios[0].first = 0x70008u;
		auto bad = buildSynthDmc(0x00020017u, { badSecs[0] });
		expectFail(bad, xedmc::FailReason::MmioOutOfWhitelist);
	}
	// Out-of-whitelist Pipe A handler MMIO must fail whole load BEFORE any Main write!
	{
		auto badSecs = secs;
		badSecs[2].mmios[0].first = 0x45504u; // DC_STATE_EN not in 0x5F000..0x5F0FF
		auto bad = buildSynthDmc(0x00020017u, { badSecs[0], badSecs[2] });
		expectFail(bad, xedmc::FailReason::MmioOutOfWhitelist);
	}
	// Exceeding tightened 28 KB SRAM ceiling (0x86FFC + 8B -> 0x87004 > 0x87000)
	{
		auto badSecs = secs;
		badSecs[0].startMmio = 0x86FFCu;
		auto bad = buildSynthDmc(0x00020017u, { badSecs[0] });
		expectFail(bad, xedmc::FailReason::MmioOutOfWhitelist);
	}
	// Exceeding tightened 28 KB Pipe A SRAM ceiling (0x96FFC + 8B -> 0x97004 > 0x97000)
	{
		auto badSecs = secs;
		badSecs[2].startMmio = 0x96FFCu;
		auto bad = buildSynthDmc(0x00020017u, { badSecs[0], badSecs[2] });
		expectFail(bad, xedmc::FailReason::MmioOutOfWhitelist);
	}
	// Unaligned MMIO handler address
	{
		auto badSecs = secs;
		badSecs[0].mmios[0].first = 0x8F075u;
		auto bad = buildSynthDmc(0x00020017u, { badSecs[0] });
		expectFail(bad, xedmc::FailReason::MmioOutOfWhitelist);
	}
	// Bad version (major < 2)
	{
		auto bad = buildSynthDmc(0x00010005u, { secs[0] });
		expectFail(bad, xedmc::FailReason::BadVersion);
	}
}

static void testDmcRealFileIfPresent() {
	const char *candidates[] = {
		"firmware/mtl_dmc.bin",
		"intelxe-mtl/firmware/mtl_dmc.bin",
		"../../firmware/mtl_dmc.bin",
	};
	std::vector<uint8_t> raw;
	const char *foundPath = nullptr;
	for (const char *path : candidates) {
		std::ifstream f(path, std::ios::binary | std::ios::ate);
		if (!f) continue;
		const auto sz = f.tellg();
		if (sz <= 0) continue;
		raw.resize(static_cast<size_t>(sz));
		f.seekg(0);
		f.read(reinterpret_cast<char *>(raw.data()), sz);
		foundPath = path;
		break;
	}
	if (!foundPath) {
		puts("dmc_real_file: SKIP (firmware/mtl_dmc.bin not fetched)");
		return;
	}
	xedmc::State st = {};
	uint32_t writes = 0;
	uint32_t maskedPipeAEvts = 0;
	const bool ok = xedmc::parseAndLoad(raw.data(), raw.size(), xedmc::kWildcard, xedmc::kWildcard, st,
	    [&](uint32_t addr, uint32_t val) {
		    const bool validMain = xedmc::isRamRangeAllowed(xedmc::kDmcIdMain, addr, 4u) ||
		                           xedmc::isHandlerMmioAllowed(xedmc::kDmcIdMain, addr);
		    const bool validPipeA = xedmc::isRamRangeAllowed(xedmc::kDmcIdPipeA, addr, 4u) ||
		                            xedmc::isHandlerMmioAllowed(xedmc::kDmcIdPipeA, addr);
		    assert(validMain || validPipeA);
		    if (xedmc::isPipeAEvtCtlAddr(addr)) {
			    assert((val & ~0x80000000u) == 0x00030100u);
			    if (val & 0x80000000u) ++maskedPipeAEvts;
		    }
		    ++writes;
	    });
	assert(ok && st.loaded && st.failReason == xedmc::FailReason::None);
	assert(st.versionMajor() == 2 && st.versionMinor() == 23);
	assert(st.mainSize == 23924u && st.mainHandlers == 5u && st.mainStartMmio == 0x80000u);
	assert(st.pipeASize == 10440u && st.pipeAHandlers == 9u && st.pipeAStartMmio == 0x90000u);
	// 16 pre-disable writes per section (32 total) + Main SRAM+handlers + Pipe A SRAM+handlers
	assert(writes == 32u + (23924u / 4u) + 5u + (10440u / 4u) + 9u);
	assert(maskedPipeAEvts == 4u); // real mtl_dmc.bin has 4 Pipe A EVT_CTL slots with bit 31 set
	printf("dmc_real_file: PASS (%s ver=%u.%u main=%uB pipeA=%uB writes=%u maskedPipeAEvts=%u)\n",
	       foundPath, st.versionMajor(), st.versionMinor(), st.mainSize, st.pipeASize, writes, maskedPipeAEvts);
}

static void testPsrRegistersAndBitfields() {
	// Display 12+/14.00 exact register offsets (golden vectors against Linux intel_psr_regs.h)
	static_assert(xepsr::EDP_PSR_CTL(0) == 0x60800u, "_PSR_CTL_A");
	static_assert(xepsr::EDP_PSR_IMR(0) == 0x60814u, "_PSR_IMR_A");
	static_assert(xepsr::EDP_PSR_IIR(0) == 0x60818u, "_PSR_IIR_A");
	static_assert(xepsr::EDP_PSR_STATUS(0) == 0x60840u, "_PSR_STATUS_A");
	static_assert(xepsr::EDP_PSR_DEBUG(0) == 0x60860u, "_PSR_DEBUG_A");
	static_assert(xepsr::EDP_PSR2_CTL(0) == 0x60900u, "_PSR2_CTL_A");
	static_assert(xepsr::EDP_PSR2_STATUS(0) == 0x60940u, "_PSR2_STATUS_A");
	static_assert(xepsr::CURSURFLIVE(0) == 0x700ACu, "_CURSURFLIVE_A");

	// EDP_PSR_CTL exact bitfields
	static_assert(xepsr::kPsrEnable == (1u << 31), "EDP_PSR_ENABLE");
	static_assert(xepsr::kPsrRestorePsrActiveCtxMask == (1u << 29), "EDP_PSR_RESTORE_PSR_ACTIVE_CTX_MASK");
	static_assert(xepsr::kPsrLinkStandby == (1u << 27), "EDP_PSR_LINK_STANDBY");
	static_assert(xepsr::kPsrCrcEnable == (1u << 10), "EDP_PSR_CRC_ENABLE");
	static_assert(xepsr::kPsrTp2Tp3TimeShift == 8u, "EDP_PSR_TP2_TP3_TIME shift");
	static_assert(xepsr::kPsrTp4TimeShift == 6u && xepsr::kPsrTp4Time0Us == (3u << 6), "EDP_PSR_TP4_TIME_0us");
	static_assert(xepsr::kPsrTp1TimeShift == 4u, "EDP_PSR_TP1_TIME shift");

	// EDP_PSR_DEBUG exact bitfields
	static_assert(xepsr::kPsrDebugMaskDispRegWrite == (1u << 16), "MASK_DISP_REG_WRITE");
	static_assert(xepsr::kPsrDebugMaskHpd == (1u << 25), "MASK_HPD");
	static_assert(xepsr::kPsrDebugMaskMemup == (1u << 26), "MASK_MEMUP");
	static_assert(xepsr::kPsrDebugMaskLpsp == (1u << 27), "MASK_LPSP");
	static_assert(xepsr::kPsrDebugMaskMaxSleep == (1u << 28), "MASK_MAX_SLEEP");
	assert(xepsr::psrDebugMask(false) == 0x1E000000u);
	assert((xepsr::psrDebugMask(false) & xepsr::kPsrDebugMaskDispRegWrite) == 0u);
	assert((xepsr::psrDebugMask(false) & 0xEu) == 0u); // never set legacy bits 1..3
	assert(xepsr::psrDebugMask(true) == (0x1E000000u | (1u << 16)));

	// EDP_PSR2_CTL exact bitfields
	static_assert(xepsr::kPsr2Enable == (1u << 31), "EDP_PSR2_ENABLE");
	static_assert(xepsr::kPsr2SuTrackEnable == (1u << 30), "EDP_SU_TRACK_ENABLE");
	static_assert(xepsr::kPsr2BlockCountMask == (1u << 28), "TGL_EDP_PSR2_BLOCK_COUNT_MASK");
	static_assert(xepsr::kPsr2YCoordEnable == (1u << 25), "EDP_PSR2_SU_SDP_SCANLINE / Y_COORD");
}

static void testPsrCapsMatrix() {
	// Live MateBook 14 2024 EDO142 panel vector: d070=03 d071=3a
	const auto edo = xepsr::parseCaps(0x03u, 0x3Au, true, true, 0x01u, true);
	assert(edo.valid);
	assert(edo.version == 3u);
	assert(edo.psr1Supported && edo.psr2Supported && edo.yCoordSupported && !edo.earlyTransportSupported);
	assert(!edo.noTrainOnExit);
	assert(edo.setupTimeCode == 5u && edo.setupTimeUs == 55u);
	assert(edo.yCoordRequired && edo.suGranularityRequired && !edo.auxFrameSyncNotNeeded);
	assert(edo.alpmSupported && !edo.alpmAuxLessSupported);
	const auto p2 = xepsr::validatePsr2Params(edo, 2880u, 1800u, 320u, 4u, 1u);
	assert(p2.ready && p2.needsYCoord && p2.needsGranularity);

	// PSR1-only sink (d070=01, d071=01 -> no_train_on_exit=1, setup=330us)
	const auto p1 = xepsr::parseCaps(0x01u, 0x01u, true, true);
	assert(p1.valid && p1.psr1Supported && !p1.psr2Supported && p1.noTrainOnExit && p1.setupTimeUs == 330u);
	assert(!xepsr::validatePsr2Params(p1, 2880u, 1800u, 400u).ready);

	// PSR2 + Early Transport (d070=04, d071=5C -> setup=0us, y-coord req, aux frame sync not needed)
	const auto et = xepsr::parseCaps(0x04u, 0x5Cu, true, true);
	assert(et.valid && et.psr2Supported && et.yCoordSupported && et.earlyTransportSupported);
	assert(et.setupTimeCode == 6u && et.setupTimeUs == 0u && et.auxFrameSyncNotNeeded);

	// Unsupported sink (d070=00)
	const auto none = xepsr::parseCaps(0x00u, 0x00u, true, true);
	assert(none.valid && !none.psr1Supported && !none.psr2Supported);

	// Invalid AUX read
	const auto inv = xepsr::parseCaps(0x03u, 0x3Au, false, true);
	assert(!inv.valid && !inv.psr1Supported);
}

static void testPsrStateMachine() {
	const auto edo = xepsr::parseCaps(0x03u, 0x3Au, true, true);

	// Eligibility & VRR mutual exclusion matrix (software + rollback + hardware CTL/STATUS)
	assert(!xepsr::isVrrBusy(false, false, false, 0u, 0u));
	assert(xepsr::isVrrBusy(true, false, false, 0u, 0u));
	assert(xepsr::isVrrBusy(false, true, false, 0u, 0u));
	assert(xepsr::isVrrBusy(false, false, true, 0u, 0u)); // rollback pending!
	assert(xepsr::isVrrBusy(false, false, false, xepsr::kVrrCtlEnableBit, 0u));
	assert(xepsr::isVrrBusy(false, false, false, 0u, xepsr::kVrrStatusLiveBit));
	assert(xepsr::isVrrBusy(false, false, false, ~0u, 0u));

	xepsr::Reason reason = xepsr::Reason::Ok;
	assert(!xepsr::canEnable(edo, true, true, 0, false, false, 320u, &reason) && reason == xepsr::Reason::OptInDisabled);
	assert(!xepsr::canEnable(edo, false, true, 0, false, true, 320u, &reason) && reason == xepsr::Reason::NotEligiblePlatform); // BMG blocked!
	assert(!xepsr::canEnable(edo, true, false, 0, false, true, 320u, &reason) && reason == xepsr::Reason::NotEligiblePlatform);
	assert(!xepsr::canEnable(edo, true, true, 1, false, true, 320u, &reason) && reason == xepsr::Reason::NotEligiblePlatform);
	assert(!xepsr::canEnable(edo, true, true, 0, true, true, 320u, &reason) && reason == xepsr::Reason::BlockedByVrr);
	assert(!xepsr::canEnable(edo, true, true, 0, false, true, 40u, &reason) && reason == xepsr::Reason::SetupTimeExceedsVblank);
	assert(xepsr::canEnable(edo, true, true, 0, false, true, 320u, &reason) && reason == xepsr::Reason::Ok);

	// Mock Display 14.00 MMIO + DPCD registers (pre-seed bit 29 RESTORE_PSR_ACTIVE_CTX_MASK to verify RMW preservation)
	std::map<uint32_t, uint32_t> mmio;
	std::vector<std::pair<uint32_t, uint8_t>> dpcdWrites;
	std::map<uint32_t, uint8_t> dpcd;
	mmio[xepsr::EDP_PSR_CTL(0)] = xepsr::kPsrRestorePsrActiveCtxMask;
	mmio[xepsr::EDP_PSR_STATUS(0)] = 0;
	mmio[xepsr::EDP_PSR2_CTL(0)] = 0;
	mmio[xepsr::EDP_PSR2_STATUS(0)] = 0;
	mmio[xepsr::CURSURFLIVE(0)] = 0xFBF00000u;

	auto rd = [&](uint32_t r) -> uint32_t { return mmio[r]; };
	auto wr = [&](uint32_t r, uint32_t v) { mmio[r] = v; };
	bool auxAllow = true;
	auto auxW = [&](uint32_t a, uint8_t v) -> bool {
		if (!auxAllow) return false;
		dpcdWrites.emplace_back(a, v);
		dpcd[a] = v;
		return true;
	};
	std::vector<uint32_t> delaySteps;
	uint32_t delayedUs = 0;
	auto delay = [&](uint32_t us) { delaySteps.push_back(us); delayedUs += us; };

	// 1. AUX failure during enable fails closed (EDP_PSR_CTL stays disabled)
	xepsr::State st = {};
	st.optInEnabled = true;
	auxAllow = false;
	assert(!xepsr::enablePsr1(0, edo, st, rd, wr, auxW, delay));
	assert(!st.active && st.auxFailures == 1u && st.lastReason == xepsr::Reason::AuxFailed);
	assert((mmio[xepsr::EDP_PSR_CTL(0)] & xepsr::kPsrEnable) == 0u);

	// 2. Clean PSR1 enable: two-step DPCD 0x170 write, bit 29 RMW preserved, exact bitfields!
	auxAllow = true;
	dpcdWrites.clear();
	assert(xepsr::enablePsr1(0, edo, st, rd, wr, auxW, delay));
	assert(st.active && !st.psr2Active && st.enables == 1u);
	assert(dpcdWrites.size() == 2u);
	assert(dpcdWrites[0] == std::make_pair(xepsr::DP_PSR_EN_CFG, uint8_t(xepsr::DP_PSR_MAIN_LINK_ACTIVE | xepsr::DP_PSR_CRC_VERIFICATION)));
	assert(dpcdWrites[1] == std::make_pair(xepsr::DP_PSR_EN_CFG, uint8_t(xepsr::DP_PSR_ENABLE | xepsr::DP_PSR_MAIN_LINK_ACTIVE | xepsr::DP_PSR_CRC_VERIFICATION)));
	const uint32_t expectedCtl = xepsr::kPsrRestorePsrActiveCtxMask | xepsr::kPsrEnable | xepsr::kPsrLinkStandby |
	                             (xepsr::kDefaultMaxSleepFrames << xepsr::kPsrMaxSleepShift) |
	                             xepsr::kPsrCrcEnable |
	                             (xepsr::kPsrTpTime0Us << xepsr::kPsrTp2Tp3TimeShift) |
	                             xepsr::kPsrTp4Time0Us |
	                             (xepsr::kPsrTpTime0Us << xepsr::kPsrTp1TimeShift) |
	                             xepsr::kDefaultIdleFrames;
	assert(mmio[xepsr::EDP_PSR_CTL(0)] == expectedCtl);
	assert(mmio[0x60814u] == xepsr::kPsrIrqAll); // _PSR_IMR_A
	assert(mmio[0x60818u] == xepsr::kPsrIrqAll); // _PSR_IIR_A
	assert(mmio[0x60860u] == 0x1E000000u);       // _PSR_DEBUG_A: bits 25..28 only, bit 16 = 0

	// 3. Hardware idle recognition (SRDENT_ON = 7) & activity exit nudge via CURSURFLIVE
	mmio[xepsr::EDP_PSR_STATUS(0)] = xepsr::kPsrStateSrdEntOn << xepsr::kPsrStatusStateShift;
	assert(xepsr::isIdleFromHardware(mmio[xepsr::EDP_PSR_CTL(0)], mmio[xepsr::EDP_PSR_STATUS(0)], 0, 0));
	uint32_t curWrites = 0;
	assert(xepsr::triggerExit(0, rd, [&](uint32_t r, uint32_t v) {
		assert(r == xepsr::CURSURFLIVE(0) && v == 0xFBF00000u);
		++curWrites;
		mmio[r] = v;
	}));
	assert(curWrites == 1u);

	// 4. Safe disable polling transitions from SRDENT_ON -> SRDOFFACK -> IDLE (fast 100us steps)
	int polls = 0;
	delayedUs = 0;
	delaySteps.clear();
	auto rdTransition = [&](uint32_t r) -> uint32_t {
		if (r == xepsr::EDP_PSR_STATUS(0)) {
			++polls;
			if (polls == 1) return xepsr::kPsrStateSrdEntOn << xepsr::kPsrStatusStateShift;
			if (polls == 2) return xepsr::kPsrStateSrdOffAck << xepsr::kPsrStatusStateShift;
			return xepsr::kPsrStateIdle << xepsr::kPsrStatusStateShift;
		}
		return mmio[r];
	};
	assert(xepsr::disable(0, st, rdTransition, wr, auxW, delay, 5000u));
	assert(!st.active && st.disables == 1u && st.exitTimeouts == 0u);
	assert((mmio[xepsr::EDP_PSR_CTL(0)] & xepsr::kPsrEnable) == 0u);
	assert((mmio[xepsr::EDP_PSR_CTL(0)] & xepsr::kPsrRestorePsrActiveCtxMask) != 0u); // preserved!
	assert(dpcd[xepsr::DP_PSR_EN_CFG] == 0u);
	assert(delayedUs == 200u && delaySteps.size() == 2u && delaySteps[0] == 100u && delaySteps[1] == 100u);

	// 5. Sleep/wake re-enable & adaptive backoff timeout protection (5x100us fast then 1000us slow, bounded!)
	assert(xepsr::enablePsr1(0, edo, st, rd, wr, auxW, delay));
	assert(st.active && st.enables == 2u);
	delayedUs = 0;
	delaySteps.clear();
	mmio[xepsr::EDP_PSR_STATUS(0)] = xepsr::kPsrStateSrdEnt << xepsr::kPsrStatusStateShift; // stuck active
	assert(!xepsr::disable(0, st, rd, wr, auxW, delay, 2500u));
	assert(!st.active && st.exitTimeouts == 1u && st.lastReason == xepsr::Reason::DisableTimeout);
	assert(delayedUs == 2500u);
	// 5 fast polls (100us each = 500us) + 2 slow polls (1000us each = 2000us) = 7 steps total
	assert(delaySteps.size() == 7u && delaySteps[4] == 100u && delaySteps[5] == 1000u && delaySteps[6] == 1000u);
	assert(dpcd[xepsr::DP_PSR_EN_CFG] == 0u);
}

static void testFrameTracePsrIdle() {
	static_assert(xft::kAbiVersion == 1u, "XFT ABI version must stay 1");
	static_assert(sizeof(xft::Record) == 56u, "xft::Record size unchanged");
	static_assert(sizeof(xft::Header) == 120u, "xft::Header size unchanged");
	static_assert(sizeof(xft::Snapshot) == 120u + 256u * 56u, "xft::Snapshot size unchanged");
	static_assert(xft::Flags::PsrIdle == 4096u && xft::PsrIdle == 4096u, "PsrIdle flag bit");

	xft::IntelXeFrameTrace t = {};
	t.newEpoch(0);
	xft::Record r1 = {};
	r1.pipe = 0; r1.hwFrame = 100; r1.hwStampUs = 100 * 8333u; r1.periodNs = 8333333;
	r1.flags = xft::Scan | xft::IRQ;
	t.add(r1);

	// PSR idle sample without frame advance must be recorded without distorting scan/present totals.
	xft::Record rIdle = {};
	rIdle.pipe = 0; rIdle.hwFrame = 100; rIdle.hwStampUs = 100 * 8333u; rIdle.periodNs = 8333333;
	rIdle.flags = xft::PsrIdle | xft::IRQ;
	t.add(rIdle);

	xft::Record rScanIdle = {};
	rScanIdle.pipe = 0; rScanIdle.hwFrame = 101; rScanIdle.hwStampUs = 101 * 8333u; rScanIdle.periodNs = 8333333;
	rScanIdle.flags = xft::Scan | xft::PsrIdle | xft::IRQ;
	t.add(rScanIdle);

	xft::Snapshot snap = {};
	assert(t.snapshot(snap));
	assert(snap.h.magic == 0x31544658u && snap.h.version == 1u && snap.h.recordSize == sizeof(xft::Record));
	assert(snap.h.scanSamples == 2u && snap.h.presentSamples == 0u);
	assert(snap.h.writeSeq == 3u);
	assert(xft::psrIdleCount(snap) == 2u);
}

} // namespace

int main() {
	testDmcSynthetic();
	testDmcRealFileIfPresent();
	testPsrRegistersAndBitfields();
	testPsrCapsMatrix();
	testPsrStateMachine();
	testFrameTracePsrIdle();
	puts("dmc_psr_test: PASS");
	return 0;
}
