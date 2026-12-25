// SPDX-License-Identifier: MIT
#include "IntelXeHdr.hpp"
#include "IntelXeCtm.hpp"
#include "IntelXeUma.h"
#include "../../nullmoth/kexts/NVRMAGDC/nvrm-agdc-k5.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static uint32_t readU32Le(const uint8_t *p, unsigned off) {
	return uint32_t(p[off]) | (uint32_t(p[off + 1]) << 8) |
	       (uint32_t(p[off + 2]) << 16) | (uint32_t(p[off + 3]) << 24);
}

static uint16_t readU16Le(const uint8_t *p, unsigned off) {
	return uint16_t(p[off]) | (uint16_t(p[off + 1]) << 8);
}

static uint32_t f32Bits(float f) {
	uint32_t b = 0;
	memcpy(&b, &f, sizeof b);
	return b;
}

static void testFormatsAndTile4Dpt() {
	using namespace xehdr;
	const auto bgra = describeFormat(kFourccBgra);
	assert(bgra.kind == PixelFormat::Bgra && bgra.cpp == 4 && bgra.bpc == 8);
	assert(bgra.planeCtlFormat == kPlaneCtlFormatXrgb8888 && !bgra.rgbOrder && !bgra.requiresPlaneCsc);

	const auto l10r = describeFormat(kFourccL10r);
	assert(l10r.kind == PixelFormat::L10r && l10r.cpp == 4 && l10r.bpc == 10);
	assert(l10r.planeCtlFormat == kPlaneCtlFormatXrgb2101010 && !l10r.rgbOrder && !l10r.requiresPlaneCsc);

	const auto w30r = describeFormat(kFourccW30r);
	assert(w30r.kind == PixelFormat::W30r && w30r.cpp == 4 && w30r.bpc == 10);
	assert(w30r.extendedRange && w30r.requiresPlaneCsc);
	assert(!canScanoutW30r(false) && canScanoutW30r(true));
	const auto csc = w30rRangeExpansionCsc();
	assert(csc.preoff[0] == 0x19FEu && csc.preoff[1] == 0x19FEu && csc.preoff[2] == 0x19FEu);
	assert(csc.coeff[0] == (0x6800u << 16) && csc.coeff[2] == 0x6800u && csc.coeff[5] == (0x6800u << 16));
	assert(csc.postoff[0] == 0u && csc.postoff[1] == 0u && csc.postoff[2] == 0u);

	const auto rgha = describeFormat(kFourccRgha);
	assert(rgha.kind == PixelFormat::Rgha && rgha.cpp == 8 && rgha.bpc == 16);
	assert(rgha.planeCtlFormat == (6u << 24) && rgha.rgbOrder && rgha.floatingPoint && rgha.extendedRange);

	const auto bad = describeFormat(0x5231306bu); // R10k unsupported
	assert(bad.kind == PixelFormat::Unknown && bad.cpp == 0);

	// PLANE_CTL programming preserves unrelated enable/tiling bits
	const uint32_t baseCtl = 0x80001400u; // enable + Tile4
	uint32_t outCtl = 0;
	assert(applyPlaneCtlFormat(baseCtl, kFourccBgra, false, outCtl));
	assert(outCtl == (baseCtl | (4u << 24)));
	assert(applyPlaneCtlFormat(outCtl, kFourccL10r, false, outCtl));
	assert(outCtl == (baseCtl | (2u << 24)));
	assert(!applyPlaneCtlFormat(baseCtl, kFourccW30r, false, outCtl)); // blocked without plane CSC
	assert(applyPlaneCtlFormat(baseCtl, kFourccW30r, true, outCtl));
	assert(outCtl == (baseCtl | (2u << 24)));
	assert(applyPlaneCtlFormat(baseCtl, kFourccRgha, false, outCtl));
	assert(outCtl == (baseCtl | (6u << 24) | kPlaneCtlOrderRgbx));
	assert(!applyPlaneCtlFormat(baseCtl, 0x12345678u, true, outCtl));

	// EDO142 2880x1920 Tile4 geometry: 4 B/px vs 8 B/px (RGhA FP16)
	assert(tile4PixelsPerTileX(4) == 32u);
	assert(tile4PixelsPerTileX(8) == 16u);
	assert(tile4PixelsPerTileX(2) == 0u);

	// 4 B/px: 2880*4=11520 -> 90 tiles -> pow2 DPT stride 128 -> 128*60=7680 entries -> 15 DPT pages
	assert(dptDstStrideTiles(2880, 4) == 128u);
	assert(dptTile4Entries(2880, 1920, 4) == 7680u);
	assert(dptPages(7680u) == 15u);
	assert(tile4ScanoutStride(2880, 11520, 4, true) == 90u);
	assert(dptTile4Entries(2880, 1920, 4) == intelxeuma::dptTile4Entries(2880, 1920));
	assert(tile4ScanoutStride(2880, 11520, 4, true) == intelxeuma::tile4ScanoutStride(2880, 11520, true));

	// 8 B/px (RGhA): 2880*8=23040 -> 180 tiles -> pow2 DPT stride 256 -> 256*60=15360 entries -> 30 DPT pages
	assert(dptDstStrideTiles(2880, 8) == 256u);
	assert(dptTile4Entries(2880, 1920, 8) == 15360u);
	assert(dptPages(15360u) == 30u);
	assert(tile4ScanoutStride(2880, 23040, 8, true) == 180u);
	assert(tile4ScanoutStride(2880, 23040, 8, false) == 180u);
	assert(linearScanoutStride(2880, 23040, 8) == 360u);
	assert(fitsSurface(true, 2880, 1920, 23040, 8, 23040ull * 1920ull));
	assert(!fitsSurface(true, 2880, 1920, 23040, 8, 23040ull * 1920ull - 4096ull));
	assert(!fitsSurface(true, 2880, 1920, 11520, 8, 23040ull * 1920ull)); // pitch too narrow for 8B/px
	assert(!fitsSurface(true, 2888, 1920, 23168, 8, 23168ull * 1920ull)); // width not multiple of 16 px
	assert(fitsSurface(true, 16, 32, 128, 8, 4096ull)); // minimum 1-tile 8-bpp Tile4 surface
	assert(!fitsSurface(true, 16, 32, 128, 4, 4096ull)); // 4-bpp needs width multiple of 32

	// Multi-run DPT population for 8-bpp RGhA (32x64 = 2 cols x 2 rows, pow2 dst=8 -> 16 entries -> 1 DPT page)
	struct Run { uint64_t dpa, len; };
	const Run runs[2] = { {0x100000ull, 8192ull}, {0x200000ull, 8192ull} };
	std::vector<uint64_t> table(512, 0xdeadbeefull);
	assert(fillDptTiled(table.data(), 32, 64, 256, 8, 4, runs, 2, 0));
	// Row 0: cols 0..1 from run 0, cols 2..7 padded 0
	assert(table[0] == (0x100000ull | 1ull | (2ull << 52)));
	assert(table[1] == (0x101000ull | 1ull | (2ull << 52)));
	for (unsigned c = 2; c < 8; ++c) assert(table[c] == 0ull);
	// Row 1: cols 0..1 from run 1, cols 2..7 padded 0
	assert(table[8] == (0x200000ull | 1ull | (2ull << 52)));
	assert(table[9] == (0x201000ull | 1ull | (2ull << 52)));
	for (unsigned c = 10; c < 512; ++c) assert(table[c] == 0ull);
	// Reject short runs
	const Run shortRun[1] = { {0x100000ull, 8192ull} };
	assert(!fillDptTiled(table.data(), 32, 64, 256, 8, 4, shortRun, 1, 0));

	// Watermarks: cpp=4 matches intelxeuma bit-for-bit; cpp=8 doubles block/DDB requirements and bounds-checks
	intelxeuma::Watermarks umaLin = {};
	umaLin.reg[0] = (1u << 31) | (4u << 14) | 25u;
	umaLin.reg[1] = (1u << 31) | (8u << 14) | 50u;
	umaLin.reg[6] = (1u << 31) | (12u << 14) | 90u;
	umaLin.reg[7] = (1u << 31) | (4u << 14) | 120u;
	umaLin.reg[8] = (1u << 31) | (4u << 14) | 60u;
	intelxeuma::Watermarks umaOut = {};
	assert(intelxeuma::computeTile4Wm(umaLin, 2880, 11520, 3250, 798720, 2016, umaOut));

	Watermarks hdrLin = {}, hdrOut4 = {}, hdrOut8 = {};
	memcpy(hdrLin.reg, umaLin.reg, sizeof hdrLin.reg);
	assert(computeTile4Wm(hdrLin, 2880, 11520, 4, 3250, 798720, 2016, hdrOut4));
	assert(memcmp(hdrOut4.reg, umaOut.reg, sizeof hdrOut4.reg) == 0);

	assert(computeTile4Wm(hdrLin, 2880, 23040, 8, 3250, 798720, 2016, hdrOut8));
	assert((hdrOut8.reg[0] & 4095u) > (hdrOut4.reg[0] & 4095u));
	// Insufficient DDB blocks for 8-bpp FP16 must fail closed (e.g. 400 blocks < required minDdb)
	assert(!computeTile4Wm(hdrLin, 2880, 23040, 8, 3250, 798720, 400, hdrOut8));
}

static void testDegammaLut() {
	using namespace xehdr;
	assert(preCscGamcIndexReg(0) == 0x4A484u && preCscGamcDataReg(0) == 0x4A488u);
	assert(preCscGamcIndexReg(1) == 0x4AC84u && preCscGamcDataReg(1) == 0x4AC88u);
	// Display 14.00 PRE_CSC_GAMC_AUTO_INCREMENT is bit 10, 129 core + 2 extended = 131 entries, U3.24 fixed point
	assert(kPreCscGamcAutoInc == (1u << 10));
	assert(kDegammaCoreEntries == 129u && kDegammaTotalEntries == 131u);
	assert(kDegammaOne == 0x01000000u && kDegammaMax == 0x07FFFFFFu);

	uint32_t u324 = 0;
	assert(f32ToU3_24(f32Bits(0.0f), kDegammaMax, u324) && u324 == 0u);
	assert(f32ToU3_24(f32Bits(0.5f), kDegammaMax, u324) && u324 == 0x00800000u);
	assert(f32ToU3_24(f32Bits(1.0f), kDegammaMax, u324) && u324 == 0x01000000u);
	assert(f32ToU3_24(f32Bits(7.0f), kDegammaMax, u324) && u324 == 0x07000000u);
	assert(!f32ToU3_24(f32Bits(8.0f), kDegammaMax, u324)); // >= 8.0 overflows U3.24

	DegammaLut lin = {};
	packLinearDegamma(false, lin);
	assert(lin.enabled && !lin.extendedRange);
	assert(lin.entries[0] == 0u && lin.entries[64] == 0x00800000u && lin.entries[128] == 0x01000000u);
	assert(lin.entries[129] == 0x01000000u && lin.entries[130] == 0x01000000u);

	packLinearDegamma(true, lin);
	assert(lin.entries[129] == 0x03000000u && lin.entries[130] == 0x07000000u);

	// Resample 5-point linear ramp into 131-entry Display 14 U3.24 degamma LUT
	const uint32_t ramp[5] = { f32Bits(0.0f), f32Bits(0.25f), f32Bits(0.5f), f32Bits(0.75f), f32Bits(1.0f) };
	DegammaLut lut = {};
	assert(packDegammaFromF32(ramp, 5, false, lut));
	assert(lut.entries[0] == 0u && lut.entries[32] == 0x00400000u && lut.entries[64] == 0x00800000u &&
	       lut.entries[96] == 0x00C00000u && lut.entries[128] == 0x01000000u);
	assert(lut.entries[129] == 0x01000000u && lut.entries[130] == 0x01000000u);
	assert(applyDegammaMode(kGammaMode10Bit, lut) == (kGammaMode10Bit | kGammaModePreCscEnable));

	// Extended range allows values > 1.0 up to U3.24 max (0x07FFFFFF)
	const uint32_t extRamp[3] = { f32Bits(0.0f), f32Bits(1.0f), f32Bits(2.0f) };
	assert(!packDegammaFromF32(extRamp, 3, false, lut)); // > 1.0 rejected in SDR mode
	assert(packDegammaFromF32(extRamp, 3, true, lut));
	assert(lut.entries[0] == 0u && lut.entries[64] == 0x01000000u && lut.entries[128] == 0x02000000u);
	assert(lut.entries[129] == 0x06000000u && lut.entries[130] == kDegammaMax); // 7 * 2.0 clamped to 0x07FFFFFF

	// Reject NaN, Inf, negative, bad count
	const uint32_t badNan[2] = { f32Bits(0.0f), 0x7fc00000u };
	const uint32_t badInf[2] = { f32Bits(0.0f), 0x7f800000u };
	const uint32_t badNeg[2] = { f32Bits(-0.1f), f32Bits(1.0f) };
	assert(!packDegammaFromF32(badNan, 2, true, lut));
	assert(!packDegammaFromF32(badInf, 2, true, lut));
	assert(!packDegammaFromF32(badNeg, 2, true, lut));
	assert(!packDegammaFromF32(ramp, 1, false, lut));
	assert(!packDegammaFromF32(nullptr, 5, false, lut));

	// DegammaRequest ABI: valid pack, disable (count=0), and invalid header rejection
	DegammaRequest req = {};
	req.version = 1u;
	req.flags = 0u;
	req.count = 5u;
	for (unsigned i = 0; i < 5u; ++i) req.entries[i] = ramp[i];
	assert(packDegammaTable(req, lut) && lut.enabled && !lut.extendedRange && lut.entries[64] == 0x00800000u);
	req.count = 0u;
	assert(packDegammaTable(req, lut) && !lut.enabled);
	req.version = 2u;
	assert(!packDegammaTable(req, lut));
	req.version = 1u; req.flags = 2u; req.count = 5u;
	assert(!packDegammaTable(req, lut));
	req.flags = 0u; req.reserved = 1u;
	assert(!packDegammaTable(req, lut));

	// 3-channel single-channel verification: equal RGB (+0.0 == -0.0) passes; divergent RGB fails closed
	const uint32_t rEq[3] = { f32Bits(0.0f),  f32Bits(0.5f), f32Bits(1.0f) };
	const uint32_t gEq[3] = { f32Bits(-0.0f), f32Bits(0.5f), f32Bits(1.0f) };
	const uint32_t bEq[3] = { f32Bits(0.0f),  f32Bits(0.5f), f32Bits(1.0f) };
	assert(packDegammaFromRgbF32(rEq, gEq, bEq, 3u, false, lut) && lut.enabled && lut.entries[64] == 0x00800000u);
	const uint32_t bDiv[3] = { f32Bits(0.0f), f32Bits(0.6f), f32Bits(1.0f) };
	assert(!packDegammaFromRgbF32(rEq, gEq, bDiv, 3u, false, lut));

	// MMIO write sequence: PRE_CSC_GAMC_INDEX 0 -> auto-inc (1<<10) -> 131 data writes -> INDEX 0
	struct MmioOp { uint32_t reg, val; };
	std::vector<MmioOp> ops;
	writeDegammaRegs(0, lut, [&](uint32_t reg, uint32_t val) { ops.push_back({reg, val}); });
	assert(ops.size() == 2u + kDegammaTotalEntries + 1u);
	assert(ops[0].reg == 0x4A484u && ops[0].val == 0u);
	assert(ops[1].reg == 0x4A484u && ops[1].val == kPreCscGamcAutoInc);
	for (uint32_t i = 0; i < kDegammaTotalEntries; ++i) {
		assert(ops[2u + i].reg == 0x4A488u && ops[2u + i].val == lut.entries[i]);
	}
	assert(ops.back().reg == 0x4A484u && ops.back().val == 0u);

	// GAMMA_MODE coexistence: POST_CSC_GAMMA_ENABLE (bit 30) and PRE_CSC_GAMMA_ENABLE (bit 31) never clobber each other
	const uint32_t bootMode = 0x00000000u;
	DegammaLut offLut = {};
	assert(gammaModeCoexist(bootMode, false, false, lut) == bootMode);
	assert(gammaModeCoexist(bootMode, true,  false, lut) == (kGammaModePostCscEnable | kGammaMode10Bit));
	assert(gammaModeCoexist(bootMode, false, true,  lut) == kGammaModePreCscEnable);
	assert(gammaModeCoexist(bootMode, true,  true,  lut) == (kGammaModePreCscEnable | kGammaModePostCscEnable | kGammaMode10Bit));
	assert(gammaModeCoexist(bootMode, true,  true,  offLut) == (kGammaModePostCscEnable | kGammaMode10Bit));
}

static void testHdr10SdpGoldenVectors() {
	using namespace xehdr;
	// EDO142 HDR10 PQ + Display P3 with over-limit content metadata -> clamped to 508 / 455 / 0.004 nit
	const HdrMetadata meta = makeEdo142Hdr10Metadata(kPrimariesDisplayP3, 4000u, 1000u);
	assert(meta.maxMasteringNits == 508u);
	assert(meta.minMastering10k == 40u);
	assert(meta.maxCllNits == 508u);
	assert(meta.maxFallNits == 455u);

	DpSdpPacket sdp = {};
	assert(packHdr10Sdp(meta, sdp));
	// DP 1.4a §2.2.5.7.5 + Linux intel_dp_setup_hdr_metadata_infoframe_sdp golden bytes
	assert(sdp.header[0] == 0x00u);
	assert(sdp.header[1] == 0x87u);
	assert(sdp.header[2] == 0x1Du);
	assert(sdp.header[3] == 0x4Cu); // 0x13 << 2
	assert(sdp.payload[0] == 0x01u); // CTA DRM version 1
	assert(sdp.payload[1] == 0x1Au); // 26-byte payload
	const uint8_t *db = &sdp.payload[2];
	assert(db[0] == 0x02u); // PQ ST 2084
	assert(db[1] == 0x00u); // Static Metadata Type 1
	// Display P3 primaries (G, B, R) + D65 white point
	assert(readU16Le(db, 2)  == 13250u && readU16Le(db, 4)  == 34500u); // G(0.265, 0.690)
	assert(readU16Le(db, 6)  == 7500u  && readU16Le(db, 8)  == 3000u);  // B(0.150, 0.060)
	assert(readU16Le(db, 10) == 34000u && readU16Le(db, 12) == 16000u); // R(0.680, 0.320)
	assert(readU16Le(db, 14) == 15635u && readU16Le(db, 16) == 16450u); // D65(0.3127, 0.3290)
	assert(readU16Le(db, 18) == 508u);  // maxMasteringNits
	assert(readU16Le(db, 20) == 40u);   // minMastering (0.0040 nit)
	assert(readU16Le(db, 22) == 508u);  // maxCLL clamped to 508
	assert(readU16Le(db, 24) == 455u);  // maxFALL clamped to 455
	assert(sdp.payload[28] == 0x00u && sdp.payload[29] == 0x00u);

	// Rec.2020 + SDR EOTF=0 packet
	const HdrMetadata sdrMeta = makeSdrMetadata(kPrimariesRec2020, 400u);
	assert(packHdr10Sdp(sdrMeta, sdp));
	assert(sdp.payload[2] == 0x00u); // SDR EOTF=0
	assert(readU16Le(&sdp.payload[2], 2)  == 8500u  && readU16Le(&sdp.payload[2], 4)  == 39850u); // Rec.2020 G
	assert(readU16Le(&sdp.payload[2], 10) == 35400u && readU16Le(&sdp.payload[2], 12) == 14600u); // Rec.2020 R

	// Reject bad EOTF, bad metadata type, or out-of-range chromaticity
	HdrMetadata badMeta = meta;
	badMeta.eotf = (Eotf)4;
	assert(!packHdr10Sdp(badMeta, sdp));
	badMeta = meta; badMeta.metadataType = 1;
	assert(!packHdr10Sdp(badMeta, sdp));
	badMeta = meta; badMeta.color.whitePoint.x = 50001u;
	assert(!packHdr10Sdp(badMeta, sdp));

	// Display 14.00 DRM DIP MMIO packing and Linux hsw_write_infoframe ordering
	assert(videoDipCtlReg(0) == 0x60200u && videoDipDrmDataReg(0, 0) == 0x60440u && videoDipDrmDataReg(0, 7) == 0x6045Cu);
	assert(kVideoDipEnableDrm == (1u << 28));
	assert(packHdr10Sdp(meta, sdp));
	DrmDipWords words = {};
	packDrmDipWords(sdp, words);
	assert(words.dw[0] == 0x4C1D8700u); // HB0=0x00, HB1=0x87, HB2=0x1D, HB3=0x4C
	assert((words.dw[1] & 0xFFFFu) == 0x1A01u); // DB0=0x01, DB1=0x1A
	assert(((words.dw[1] >> 16) & 0xFFu) == 0x02u); // EOTF=PQ ST 2084

	struct DipOp { bool isWrite; uint32_t reg, val; };
	std::vector<DipOp> log;
	uint32_t dipCtl = (1u << 20); // unrelated VSC DIP enable bit must be preserved
	auto rdDip = [&](uint32_t reg) -> uint32_t {
		log.push_back({false, reg, dipCtl});
		return reg == 0x60200u ? dipCtl : 0u;
	};
	auto wrDip = [&](uint32_t reg, uint32_t val) {
		log.push_back({true, reg, val});
		if (reg == 0x60200u) dipCtl = val;
	};
	assert(writeDrmDip(0, words, rdDip, wrDip));
	// Expected sequence: rd CTL -> wr CTL(clear bit28) -> wr DATA[1..7] -> wr DATA[0] LAST -> wr CTL(set bit28) -> posting rd CTL
	assert(log.size() == 12u);
	assert(!log[0].isWrite && log[0].reg == 0x60200u);
	assert(log[1].isWrite && log[1].reg == 0x60200u && log[1].val == (1u << 20));
	for (uint32_t i = 1u; i < 8u; ++i) {
		assert(log[1u + i].isWrite && log[1u + i].reg == 0x60440u + i * 4u && log[1u + i].val == words.dw[i]);
	}
	assert(log[9].isWrite && log[9].reg == 0x60440u && log[9].val == words.dw[0]); // header dword 0 LAST
	assert(log[10].isWrite && log[10].reg == 0x60200u && log[10].val == ((1u << 20) | kVideoDipEnableDrm));
	assert(!log[11].isWrite && log[11].reg == 0x60200u);

	log.clear();
	assert(disableDrmDip(0, rdDip, wrDip));
	assert(dipCtl == (1u << 20)); // VSC bit preserved, DRM bit cleared

	// Display 11..14 DP/eDP SST HDR Metadata SDP uses GMP DIP slot (0x602E0..0x60300, 9 dwords = 36B, bit 4)
	assert(videoDipGmpDataReg(0, 0) == 0x602E0u && videoDipGmpDataReg(0, 7) == 0x602FCu && videoDipGmpDataReg(0, 8) == 0x60300u);
	assert(videoDipGmpDataReg(1, 0) == 0x612E0u && videoDipGmpDataReg(1, 8) == 0x61300u);
	assert(kVideoDipEnableGmp == (1u << 4) && kVideoDipGmpDwords == 9u);

	log.clear();
	dipCtl = (1u << 20); // unrelated VSC DIP enable bit must be preserved
	assert(writeDpHdrSdpDip(0, words, rdDip, wrDip));
	// Expected sequence: rd CTL -> wr CTL(clear bit4) -> wr GMP[1..7] -> wr GMP[8]=0 -> wr GMP[0] LAST -> wr CTL(set bit4) -> posting rd CTL
	assert(log.size() == 13u);
	assert(!log[0].isWrite && log[0].reg == 0x60200u);
	assert(log[1].isWrite && log[1].reg == 0x60200u && log[1].val == (1u << 20));
	for (uint32_t i = 1u; i < 8u; ++i) {
		assert(log[1u + i].isWrite && log[1u + i].reg == 0x602E0u + i * 4u && log[1u + i].val == words.dw[i]);
	}
	assert(log[9].isWrite && log[9].reg == 0x60300u && log[9].val == 0u);          // 9th dword zero pad (36B GMP slot)
	assert(log[10].isWrite && log[10].reg == 0x602E0u && log[10].val == words.dw[0]); // header dword 0 LAST
	assert(log[11].isWrite && log[11].reg == 0x60200u && log[11].val == ((1u << 20) | kVideoDipEnableGmp));
	assert(!log[12].isWrite && log[12].reg == 0x60200u);
	assert(dipCtl == ((1u << 20) | kVideoDipEnableGmp));

	log.clear();
	assert(disableDpHdrSdpDip(0, rdDip, wrDip));
	assert(log.size() == 3u);
	assert(!log[0].isWrite && log[0].reg == 0x60200u);
	assert(log[1].isWrite && log[1].reg == 0x60200u && log[1].val == (1u << 20));
	assert(!log[2].isWrite && log[2].reg == 0x60200u);
	assert(dipCtl == (1u << 20)); // VSC bit preserved, GMP bit cleared

	// Calling disableDpHdrSdpDip again when bit 4 is already clear performs only a read (no write)
	log.clear();
	assert(disableDpHdrSdpDip(0, rdDip, wrDip));
	assert(log.size() == 1u && !log[0].isWrite && log[0].reg == 0x60200u);

	// Invalid transcoder or 0xFFFFFFFF MMIO read fails closed with no writes
	log.clear();
	assert(!writeDpHdrSdpDip(-1, words, rdDip, wrDip));
	assert(!writeDpHdrSdpDip(4, words, rdDip, wrDip));
	assert(!disableDpHdrSdpDip(4, rdDip, wrDip));
	auto rdDead = [&](uint32_t reg) -> uint32_t { log.push_back({false, reg, 0xFFFFFFFFu}); return 0xFFFFFFFFu; };
	assert(!writeDpHdrSdpDip(0, words, rdDead, wrDip));
	assert(!disableDpHdrSdpDip(0, rdDead, wrDip));
	for (const auto &op : log) assert(!op.isWrite);
}

static void testAuxHdrStateMachine() {
	using namespace xehdr;
	uint8_t dpcd[0x400] = {};
	// Simulate EDO142 live snapshot: d340=01, cap1=2084|Nits|SDP (0x51), cap2=AuxBright (0x01), d344=0x10, nits=250
	dpcd[0x340] = 0x01u;
	dpcd[0x341] = kIntelHdrCap1_2084Decode | kIntelHdrCap1_NitsBright | kIntelHdrCap1_SdpColorim;
	dpcd[0x342] = kIntelHdrCap2_AuxBright;
	dpcd[0x344] = kIntelHdrCtrl_NitsBright; // 0x10 at boot
	dpcd[0x354] = 250u; dpcd[0x355] = 0u;

	uint32_t failAddr = 0u;
	bool failReadback = false;
	auto aux = [&](uint32_t addr, uint8_t *buf, uint32_t len, bool write) -> bool {
		if (addr + len > sizeof dpcd) return false;
		if (write && addr == failAddr) return false;
		if (write) {
			memcpy(&dpcd[addr], buf, len);
			if (failReadback && addr == kDpcdIntelHdrCtrl) dpcd[addr] &= (uint8_t)~kIntelHdrCtrl_2084Decode;
		} else {
			memcpy(buf, &dpcd[addr], len);
		}
		return true;
	};

	AuxHdrController ctrl;
	assert(ctrl.probe(aux, kEdo142Bounds));
	assert(ctrl.state == AuxHdrState::Sdr && ctrl.supportsPq && ctrl.supportsNits && ctrl.supportsSdpColorimetry);
	assert(ctrl.sdrWhiteNits == 250u);

	// Enable HDR with requested 800 nit -> hard clamped to 455 nit full-screen cap.
	// DPCD 0x344 SDP override bit is bit 7 (0x80), while reserved bit 6 (0x40) MUST stay 0.
	assert(kIntelHdrCtrl_SdpColorim == (1u << 7));
	assert(ctrl.enableHdr(aux, 800u, true));
	assert(ctrl.state == AuxHdrState::HdrActive);
	assert(ctrl.sdrWhiteNits == 455u);
	assert(readU16Le(dpcd, 0x354) == 455u && dpcd[0x356] == 0u && dpcd[0x357] == 0u);
	assert(dpcd[0x344] == (kIntelHdrCtrl_NitsBright | kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_SdpColorim));
	assert(dpcd[0x344] == 0x91u && (dpcd[0x344] & 0x40u) == 0u);

	// Runtime luminance update clamps 0 -> 1 and 999 -> 455
	assert(ctrl.setLuminanceNits(aux, 0u) && ctrl.sdrWhiteNits == 1u && readU16Le(dpcd, 0x354) == 1u);
	assert(ctrl.setLuminanceNits(aux, 999u) && ctrl.sdrWhiteNits == 455u && readU16Le(dpcd, 0x354) == 455u);

	// Cleanly exit HDR back to SDR (keeps nits bit 4, clears 2084 + SDP)
	assert(ctrl.disableHdr(aux));
	assert(ctrl.state == AuxHdrState::Sdr && dpcd[0x344] == kIntelHdrCtrl_NitsBright);

	// Failure path 1: AUX write failure on 0x344 -> automatic rollback to SDR
	failAddr = kDpcdIntelHdrCtrl;
	assert(!ctrl.enableHdr(aux, 300u, false));
	assert(ctrl.state == AuxHdrState::FallbackSdr && ctrl.auxFailures > 0u);
	failAddr = 0u;

	// Failure path 2: readback mismatch on 0x344 (TCON refused 2084 bit) -> rollback to SDR
	failReadback = true;
	assert(!ctrl.enableHdr(aux, 300u, true));
	assert(ctrl.state == AuxHdrState::FallbackSdr);
	assert((dpcd[0x344] & (kIntelHdrCtrl_2084Decode | kIntelHdrCtrl_SdpColorim)) == 0u);
	failReadback = false;

	// Failure path 3: AUX write failure during luminance update while HDR active -> rollback to SDR
	assert(ctrl.enableHdr(aux, 200u, false) && ctrl.state == AuxHdrState::HdrActive);
	failAddr = kDpcdIntelBrightnessNits;
	assert(!ctrl.setLuminanceNits(aux, 250u));
	assert(ctrl.state == AuxHdrState::FallbackSdr);
	assert((dpcd[0x344] & kIntelHdrCtrl_2084Decode) == 0u);
	failAddr = 0u;

	// Public sleep/fault rollbackToSdr(aux) unconditionally clears 2084 + SDP bits and preserves nits bit
	assert(ctrl.enableHdr(aux, 300u, true) && ctrl.state == AuxHdrState::HdrActive && dpcd[0x344] == 0x91u);
	ctrl.rollbackToSdr(aux);
	assert(ctrl.state == AuxHdrState::FallbackSdr);
	assert(dpcd[0x344] == kIntelHdrCtrl_NitsBright);
}

static void testCtmWithOffsetAndSpatial10() {
	using namespace xectm;
	uint32_t reg = 0;
	assert(encodeOffset(f32Bits(0.0f), reg) && reg == 0x0000u);
	assert(encodeOffset(f32Bits(-0.0f), reg) && reg == 0x0000u);
	assert(encodeOffset(f32Bits(0.5f), reg) && reg == 0x0800u);
	assert(encodeOffset(f32Bits(-0.5f), reg) && reg == 0x1800u);
	assert(encodeOffset(f32Bits(-1.0f), reg) && reg == 0x1000u);
	assert(encodeOffset(f32Bits(1.0f), reg) && reg == 0x0FFFu);
	assert(!encodeOffset(f32Bits(1.001f), reg));
	assert(!encodeOffset(f32Bits(-1.001f), reg));
	assert(!encodeOffset(0x7fc00000u, reg)); // NaN
	assert(!encodeOffset(0x7f800000u, reg)); // +Inf
	assert(!encodeOffset(0xff800000u, reg)); // -Inf

	// Identity + zero offset -> active == 0, converts back to v1 Request
	Matrix id = {{
		f32Bits(1.0f), 0u, 0u, 0u,
		0u, f32Bits(1.0f), 0u, 0u,
		0u, 0u, f32Bits(1.0f), 0u,
	}};
	ExtendedRequest ext = {};
	Request base = {};
	assert(convertWithOffset(id, {}, ext) && ext.version == 2u && !ext.active);
	assert(toBaseRequest(ext, base) && base.version == 1u && !base.active);

	// Identity + non-zero post-offsets -> legacy convert() rejects, convertWithOffset() accepts
	Matrix withOff = id;
	withOff.value[3]  = f32Bits(0.25f);
	withOff.value[7]  = f32Bits(-0.5f);
	withOff.value[11] = f32Bits(0.0f);
	assert(!convert(withOff, {}, base));
	assert(convertWithOffset(withOff, {}, ext) && ext.version == 2u && ext.active == 1u);
	assert(ext.postoff[0] == 0x0400u && ext.postoff[1] == 0x1800u && ext.postoff[2] == 0x0000u);
	assert(ext.preoff[0] == 0u && ext.preoff[1] == 0u && ext.preoff[2] == 0u);
	assert(!toBaseRequest(ext, base)); // nonzero offset cannot downgrade to v1
	assert(mode(0x00000007u, ext) == 0x80000007u);
	assert(validExtendedRequest(ext) && hasOffsets(ext));
	ExtendedRequest badExt = ext;
	badExt.postoff[0] = 0x2000u; // > 13-bit mask
	assert(!validExtendedRequest(badExt));
	Request v1Req = {1u, 1u, {0x78000000u, 0u, 0x7800u, 0u, 0u, 0x78000000u}};
	ExtendedRequest promoted = fromBaseRequest(v1Req);
	assert(validExtendedRequest(promoted) && !hasOffsets(promoted) && promoted.active == 1u);
	ExtendedRequest deferred = {};
	assert(!defer(deferred, ext, false, false));
	assert(defer(deferred, ext, true, false) && deferred.postoff[0] == 0x0400u && deferred.postoff[1] == 0x1800u);

	// Reject nonzero args, NaN/Inf, out-of-range offset, all-zero 3x3
	assert(!convertWithOffset(withOff, {{1u}}, ext));
	Matrix badOff = id; badOff.value[3] = f32Bits(1.5f);
	assert(!convertWithOffset(badOff, {}, ext));
	badOff.value[3] = 0x7fc00000u;
	assert(!convertWithOffset(badOff, {}, ext));
	assert(!convertWithOffset({}, {}, ext));

	// spatial10(): native 10-bpc vs 8-bpc dithered vs DSC
	const uint32_t ddi8  = 0x80000000u; // enabled, 8-bpc
	const uint32_t ddi10 = 0x80100000u; // enabled, 10-bpc
	const uint32_t msa8  = 0x00000021u; // RGB 8-bpc
	const uint32_t msa10 = 0x00000041u; // RGB 10-bpc
	const uint32_t gopMisc = 0x00000100u; // PIPE_MISC_PIXEL_ROUNDING_TRUNC, 8-bpc, no dither

	assert(!isNative10BpcLink(ddi8, msa8, 0u));
	assert(isNative10BpcLink(ddi10, msa10, 0u));
	assert(!isNative10BpcLink(ddi10, msa10, 0x80000000u)); // DSC active

	// 8-bpc link -> spatial dithering enabled, BPC stays 8
	const uint32_t m8 = spatial10(gopMisc, ddi8, msa8, 0u);
	assert(m8 == (gopMisc | 0x10u) && pipeMiscBpc(m8) == 8u);
	// Native 10-bpc link -> BPC_10 set (0x20), dithering cleared even if previously set, GOP bit 8 preserved
	const uint32_t m10 = spatial10(gopMisc | 0x1Cu, ddi10, msa10, 0u);
	assert(m10 == (gopMisc | 0x20u) && pipeMiscBpc(m10) == 10u && (m10 & 0x1Cu) == 0u);
	// DSC active -> misc unchanged
	assert(spatial10(gopMisc, ddi10, msa10, 0x80000000u) == gopMisc);
	// Display 13/14 PIPE_MISC[7:5]: 0=8bpc, 1=10bpc, 2=6bpc, 4=12bpc (PIPE_MISC_BPC_12_ADLP), 3=reserved(0)
	assert(pipeMiscBpc(0x00u) == 8u);
	assert(pipeMiscBpc(0x20u) == 10u);
	assert(pipeMiscBpc(0x40u) == 6u);
	assert(pipeMiscBpc(0x60u) == 0u);  // reserved
	assert(pipeMiscBpc(0x80u) == 12u); // PIPE_MISC_BPC_12_ADLP

	// pipeMiscForLink(): plane-aware dithering policy
	// 1. 8-bpc link + 8-bit plane (planeWide=false) -> dither=0 (clears stale dither=1!)
	assert(pipeMiscForLink(0x01000010u, ddi8, msa8, 0u, false) == 0x01000000u);
	assert(pipeMiscForLink(0x01000000u, ddi8, msa8, 0u, false) == 0x01000000u);
	// 2. 8-bpc link + 10-bit/FP16 plane (planeWide=true) -> spatial dither=1, BPC_8
	assert(pipeMiscForLink(0x01000000u, ddi8, msa8, 0u, true) == 0x01000010u);
	// 3. Native 10-bpc link -> BPC_10 + dither=0 regardless of planeWide
	assert(pipeMiscForLink(0x01000010u, ddi10, msa10, 0u, false) == 0x01000020u);
	assert(pipeMiscForLink(0x01000010u, ddi10, msa10, 0u, true)  == 0x01000020u);
	// 4. DSC active -> preserve misc untouched
	assert(pipeMiscForLink(0x01000010u, ddi8, msa8, 0x80000000u, false) == 0x01000010u);
	assert(pipeMiscForLink(0x01000010u, ddi10, msa10, 0x80000000u, true) == 0x01000010u);
}

static uint64_t agdcPixelFormatToIopTahoe(uint32_t agdcFmt) {
	// Verified Tahoe 26.7.3 IOPresentment::AGDCPixelFormatTypeToIOPresentment mapping:
	//   BGRA/l10r bits (0x30003) -> << 32
	//   RGhA bit (0x01000000)    -> << 10 (bit 34 = 0x00000004_00000000)
	//   0x40004                  -> << 34 (0x00100010_00000000, disjoint from RGhA)
	return (uint64_t(agdcFmt & 0x30003u) << 32) |
	       (uint64_t(agdcFmt & 0x01000000u) << 10) |
	       (uint64_t(agdcFmt & 0x40004u) << 34);
}

static void testAgdcDualModeBitExact() {
	const uint32_t t[NVK5_TIMING_WORDS] = {
		NVK5_TIMING_TAG, 798720000u, 2880u, 2928u, 2960u, 3250u,
		1920u, 1944u, 1950u, 2048u, 120000u, 0u, 0u
	};
	int why = 0;
	int32_t idx = -1;

	// 1. Default SDR head: bit-for-bit identical to legacy nvk5_answer for 0x921 and 0x711
	struct NVAGDCLinkConfig linkIn = {}, linkLegacy = {}, linkNew = {};
	linkIn.id = 0;
	assert(nvk5_answer(NVK5_CMD_LINKCONFIG, &linkIn, sizeof linkIn, &linkLegacy, sizeof linkLegacy, t, sizeof t, &why) == NVK5_R_LINK);
	struct nvk5_head hSdr = { t, sizeof t, 0, 0, 0, 0, 0, 0, 0, 0 };
	assert(nvk5_answer_heads(NVK5_CMD_LINKCONFIG, &linkIn, sizeof linkIn, &linkNew, sizeof linkNew, &hSdr, 1, &why, &idx) == NVK5_R_LINK);
	assert(memcmp(&linkLegacy, &linkNew, sizeof linkLegacy) == 0);
	assert(linkNew.timing.bitsPerColorComponent == NVK5_BPC_8);
	assert(linkNew.timing.colorimetry == NVK5_COLORIMETRY_NATIVE_RGB);
	assert(linkNew.timing.dynamicRange == NVK5_DR_SDR);

	struct NVAGDCFBExtCap capIn = {}, capLegacy = {}, capNew = {};
	capIn.fbIndex = 0; capIn.type = NVK5_CAP_PLANESCALER;
	assert(nvk5_answer(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capLegacy, sizeof capLegacy, t, sizeof t, &why) == NVK5_R_CAPS);
	assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capNew, sizeof capNew, &hSdr, 1, &why, &idx) == NVK5_R_CAPS);
	assert(memcmp(&capLegacy, &capNew, sizeof capLegacy) == 0);

	// Linearization (0x04) and CSC (0x01) stay Unsupported on SDR head
	capIn.type = NVK5_CAP_LINEARIZATION;
	assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capNew, sizeof capNew, &hSdr, 1, &why, &idx) == NVK5_R_UNSUPPORTED);
	capIn.type = NVK5_CAP_CSC;
	assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capNew, sizeof capNew, &hSdr, 1, &why, &idx) == NVK5_R_UNSUPPORTED);

	// 2. Opt-in HDR head (IntelXeFBHdrReady=true): 10-bpc, HDR10/SDR, P3/BT2020, RGhA + Linearization + CSC
	constexpr uint64_t kIopBgra = 0x0001000100000000ull;
	constexpr uint64_t kIopL10r = 0x0002000200000000ull;
	constexpr uint64_t kIopRgha = 0x0004000400000000ull;
	struct nvk5_head hHdr = {
		t, sizeof t, 1024u,
		NVK5_PIXFMT_BGRA | NVK5_PIXFMT_L10R | NVK5_PIXFMT_RGHA,
		NVK5_BPC_10,
		(uint16_t)(NVK5_COLORIMETRY_NATIVE_RGB | NVK5_COLORIMETRY_DCIP3 | NVK5_COLORIMETRY_BT2020),
		(uint16_t)(NVK5_DR_SDR | NVK5_DR_HDR10),
		0u,
		129u,
		NVK5_CSC_TYPE_DEFAULT,
	};
	struct NVAGDCLinkConfig linkHdr = {};
	assert(nvk5_answer_heads(NVK5_CMD_LINKCONFIG, &linkIn, sizeof linkIn, &linkHdr, sizeof linkHdr, &hHdr, 1, &why, &idx) == NVK5_R_LINK);
	assert(linkHdr.timing.bitsPerColorComponent == NVK5_BPC_10);
	assert(linkHdr.timing.colorimetry == (NVK5_COLORIMETRY_NATIVE_RGB | NVK5_COLORIMETRY_DCIP3 | NVK5_COLORIMETRY_BT2020));
	assert(linkHdr.timing.dynamicRange == (NVK5_DR_SDR | NVK5_DR_HDR10));

	capIn.type = NVK5_CAP_PLANESCALER;
	assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capNew, sizeof capNew, &hHdr, 1, &why, &idx) == NVK5_R_CAPS);
	const uint32_t agdcFmt = readU32Le(capNew.entry[0], 0x034);
	assert(agdcFmt == (NVK5_PIXFMT_BGRA | NVK5_PIXFMT_L10R | NVK5_PIXFMT_RGHA));
	assert(agdcFmt == 0x01030003u && readU32Le(capNew.entry[0], 0x1bc) == agdcFmt);
	const uint64_t iopMask = agdcPixelFormatToIopTahoe(agdcFmt);
	assert((iopMask & kIopRgha) != 0ull);
	assert((iopMask & kIopBgra) == kIopBgra && (iopMask & kIopL10r) == kIopL10r);
	assert((iopMask & ~(kIopBgra | kIopL10r | kIopRgha)) == 0ull);

	capIn.type = NVK5_CAP_LINEARIZATION;
	assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capNew, sizeof capNew, &hHdr, 1, &why, &idx) == NVK5_R_LINEARIZATION);
	assert(capNew.count == 1u && readU32Le(capNew.entry[0], 0x00) == NVK5_GAMMA_FLAGS);
	assert(readU32Le(capNew.entry[0], 0x10) == NVK5_LIN_TYPE && readU32Le(capNew.entry[0], 0x10) == 0x8u);
	assert(readU32Le(capNew.entry[0], 0x28) == 129u);

	capIn.type = NVK5_CAP_CSC;
	assert(nvk5_answer_heads(NVK5_CMD_FBCAPEX, &capIn, sizeof capIn, &capNew, sizeof capNew, &hHdr, 1, &why, &idx) == NVK5_R_CSC);
	assert(capNew.count == 1u && readU32Le(capNew.entry[0], 0x00) == NVK5_GAMMA_FLAGS);
	assert(readU32Le(capNew.entry[0], 0x10) == NVK5_CSC_TYPE_DEFAULT && readU32Le(capNew.entry[0], 0x10) == 0x8u);
	assert(readU32Le(capNew.entry[0], 0x20) == agdcFmt);
	assert(readU32Le(capNew.entry[0], 0x24) == 0xbf800000u); // -1.0f
	assert(readU32Le(capNew.entry[0], 0x28) == 0x3f800000u); // +1.0f
}

int main() {
	testFormatsAndTile4Dpt();
	testDegammaLut();
	testHdr10SdpGoldenVectors();
	testAuxHdrStateMachine();
	testCtmWithOffsetAndSpatial10();
	testAgdcDualModeBitExact();
	puts("hdr_color_test OK");
}
