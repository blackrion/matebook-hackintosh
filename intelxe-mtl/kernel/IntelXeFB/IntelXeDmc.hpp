// SPDX-License-Identifier: MIT
// IntelXeDmc.hpp: Display 14.00 (Meteor Lake) DMC v2.x firmware parser, validator,
// and callback-based MMIO loader. Header-only and host-testable (no STL/alloc).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xedmc {

constexpr uint32_t kCssHeaderBytes   = 128u;
constexpr uint32_t kCssHeaderDwords  = 32u;
constexpr uint32_t kCssModuleType    = 9u;
constexpr uint32_t kCssHeaderVer     = 0x00010000u;

constexpr uint8_t  kPackageHeaderVer = 2u;
constexpr uint32_t kPackageMinBytes  = 16u;
constexpr uint32_t kFwInfoBytes      = 12u;
constexpr uint8_t  kWildcard         = '*';

constexpr uint8_t  kDmcIdMain        = 0u;
constexpr uint8_t  kDmcIdPipeA       = 1u;

constexpr uint32_t kDmcSignature     = 0x40403E3Eu;
constexpr uint8_t  kDmcHeaderVer     = 3u;
constexpr uint8_t  kDmcHeaderDwords  = 64u;
constexpr uint32_t kDmcHeaderBytes   = 256u;
constexpr uint32_t kDmcProjectMtl    = 0x0E00u;
constexpr uint32_t kMaxMmioCount     = 20u;

// Display 14.00 (Meteor Lake) DMC MMIO whitelist (28 KB SRAM per DMC instance).
// Main DMC: program SRAM 0x80000..0x86FFF, handlers 0x8F000..0x8F0FF.
// Pipe A DMC: program SRAM 0x90000..0x96FFF, handlers 0x5F000..0x5F0FF.
constexpr uint32_t kMainRamBase      = 0x80000u;
constexpr uint32_t kMainRamLimit     = 0x87000u;
constexpr uint32_t kMainHandlerBase  = 0x8F000u;
constexpr uint32_t kMainHandlerLimit = 0x8F100u;

constexpr uint32_t kPipeARamBase      = 0x90000u;
constexpr uint32_t kPipeARamLimit     = 0x97000u;
constexpr uint32_t kPipeAHandlerBase  = 0x5F000u;
constexpr uint32_t kPipeAHandlerLimit = 0x5F100u;

// Gen12+/Display 14.00 DMC event handler slots (8 slots per DMC).
constexpr uint32_t kGen12EvtSlots        = 8u;
constexpr uint32_t kMainEvtCtlBase       = 0x8F034u;
constexpr uint32_t kMainEvtHtpBase       = 0x8F004u;
constexpr uint32_t kPipeAEvtCtlBase      = 0x5F034u;
constexpr uint32_t kPipeAEvtHtpBase      = 0x5F004u;
constexpr uint32_t kDmcEvtCtlDisable     = 0x00030100u;
constexpr uint32_t kDmcEvtCtlEnableMask  = 0x80000000u;

// Wa_16015201720 (MTL): disable Pipe DMC clock gating before loading DMC.
constexpr uint32_t kGen9ClkgateDis0Reg   = 0x46530u;
constexpr uint32_t kWa16015201720Mask    = (1u << 15) | (1u << 14);

constexpr uint32_t kDcStateEnReg         = 0x45504u;

enum class FailReason : uint32_t {
	None = 0,
	NotEnabled,
	NoFirmware,
	TooSmall,
	BadCssMagic,
	BadCssSize,
	BadVersion,
	BadPackageHeader,
	MainNotFound,
	BadDmcHeader,
	BadProject,
	BadPayloadSize,
	BadMmioCount,
	MmioOutOfWhitelist,
	HardwareInaccessible,
};

inline const char *failReasonName(FailReason r) {
	switch (r) {
	case FailReason::None:                 return "ok";
	case FailReason::NotEnabled:           return "opt-in-disabled";
	case FailReason::NoFirmware:           return "no-firmware";
	case FailReason::TooSmall:             return "too-small";
	case FailReason::BadCssMagic:          return "bad-css-magic";
	case FailReason::BadCssSize:           return "bad-css-size";
	case FailReason::BadVersion:           return "bad-version";
	case FailReason::BadPackageHeader:     return "bad-package-header";
	case FailReason::MainNotFound:         return "main-not-found";
	case FailReason::BadDmcHeader:         return "bad-dmc-header";
	case FailReason::BadProject:           return "bad-project";
	case FailReason::BadPayloadSize:       return "bad-payload-size";
	case FailReason::BadMmioCount:         return "bad-mmio-count";
	case FailReason::MmioOutOfWhitelist:   return "mmio-out-of-whitelist";
	case FailReason::HardwareInaccessible: return "hw-inaccessible";
	}
	return "unknown";
}

struct State {
	uint32_t version         = 0;
	uint32_t date            = 0;
	uint32_t mainSize        = 0;
	uint32_t pipeASize       = 0;
	uint32_t mainHandlers    = 0;
	uint32_t pipeAHandlers   = 0;
	uint32_t handlers        = 0;
	uint32_t mainStartMmio   = 0;
	uint32_t pipeAStartMmio  = 0;
	uint32_t payloadDigest   = 0;
	uint32_t writesIssued    = 0;
	uint32_t loads           = 0;
	uint32_t failures        = 0;
	bool enabled             = false;
	bool embedded            = false;
	bool parsed              = false;
	bool loaded              = false;
	FailReason failReason    = FailReason::NotEnabled;

	uint32_t versionMajor() const { return version >> 16; }
	uint32_t versionMinor() const { return version & 0xFFFFu; }
};

struct Section {
	bool present          = false;
	uint8_t dmcId         = 0;
	uint32_t fwVersion    = 0;
	uint32_t startMmio    = 0;
	size_t payloadOff     = 0; // byte offset in image
	uint32_t fwSizeDwords = 0;
	uint32_t mmioCount    = 0;
	uint32_t mmioAddr[kMaxMmioCount] = {};
	uint32_t mmioData[kMaxMmioCount] = {};
};

struct Parsed {
	const uint8_t *image = nullptr;
	size_t imageSize     = 0;
	uint32_t version     = 0;
	uint32_t date        = 0;
	uint32_t digest      = 0;
	Section mainSec      = {};
	Section pipeASec     = {};
};

inline uint32_t rd32(const uint8_t *p, size_t off) {
	return uint32_t(p[off]) |
	       (uint32_t(p[off + 1]) << 8) |
	       (uint32_t(p[off + 2]) << 16) |
	       (uint32_t(p[off + 3]) << 24);
}

inline uint16_t rd16(const uint8_t *p, size_t off) {
	return uint16_t(uint32_t(p[off]) | (uint32_t(p[off + 1]) << 8));
}

inline bool isRamRangeAllowed(uint8_t dmcId, uint32_t startAddr, uint32_t byteLen) {
	if (!byteLen || (startAddr & 3u) != 0 || (byteLen & 3u) != 0) return false;
	const uint64_t end = uint64_t(startAddr) + uint64_t(byteLen);
	if (dmcId == kDmcIdMain)
		return startAddr >= kMainRamBase && end <= kMainRamLimit;
	if (dmcId == kDmcIdPipeA)
		return startAddr >= kPipeARamBase && end <= kPipeARamLimit;
	return false;
}

inline bool isHandlerMmioAllowed(uint8_t dmcId, uint32_t addr) {
	if ((addr & 3u) != 0) return false;
	if (dmcId == kDmcIdMain)
		return addr >= kMainHandlerBase && addr < kMainHandlerLimit;
	if (dmcId == kDmcIdPipeA)
		return addr >= kPipeAHandlerBase && addr < kPipeAHandlerLimit;
	return false;
}

inline bool isMmioAllowed(uint8_t dmcId, uint32_t addr, bool isHandler) {
	if (isHandler) return isHandlerMmioAllowed(dmcId, addr);
	return isRamRangeAllowed(dmcId, addr, 4u);
}

inline bool isPipeAEvtCtlAddr(uint32_t addr) {
	return (addr & 3u) == 0 &&
	       addr >= kPipeAEvtCtlBase &&
	       addr < kPipeAEvtCtlBase + kGen12EvtSlots * 4u;
}

// Linux disable_dmc_evt: neutralize Pipe A event handlers (LACE/FlipQ/Delayed VBlank)
// on a live scanning pipe by rewriting EVT_CTL to EVENT_ID_FALSE | EDGE_0_1.
inline uint32_t sanitizeHandlerValue(uint8_t dmcId, uint32_t addr, uint32_t val) {
	if (dmcId == kDmcIdPipeA && isPipeAEvtCtlAddr(addr))
		return (val & kDmcEvtCtlEnableMask) | kDmcEvtCtlDisable;
	return val;
}

template <class ReadMmio, class WriteMmio>
inline bool applyWa16015201720(ReadMmio &&read, WriteMmio &&write) {
	const uint32_t cur = read(kGen9ClkgateDis0Reg);
	if (cur == ~0u) return false;
	write(kGen9ClkgateDis0Reg, cur | kWa16015201720Mask);
	return true;
}

inline uint32_t fnv1aUpdate(uint32_t hash, uint32_t word) {
	for (unsigned b = 0; b < 4; ++b) {
		hash ^= (word >> (b * 8u)) & 0xFFu;
		hash *= 16777619u;
	}
	return hash;
}

inline bool parseSection(const uint8_t *data, size_t len, uint8_t dmcId,
                         uint64_t dmcOff, Section &sec, FailReason &err, uint32_t &digest) {
	if (dmcOff > len || len - dmcOff < kDmcHeaderBytes) {
		err = FailReason::BadDmcHeader;
		return false;
	}
	const size_t off = static_cast<size_t>(dmcOff);
	const uint32_t sig = rd32(data, off + 0);
	const uint8_t hlen = data[off + 4];
	const uint8_t hver = data[off + 5];
	const uint32_t project = rd32(data, off + 8);
	const uint32_t fwSizeDw = rd32(data, off + 12);
	const uint32_t fwVer = rd32(data, off + 16);
	const uint32_t startMmio = rd32(data, off + 20);
	const uint32_t mmioCount = rd32(data, off + 92);

	if (sig != kDmcSignature || hlen != kDmcHeaderDwords || hver != kDmcHeaderVer) {
		err = FailReason::BadDmcHeader;
		return false;
	}
	if (project != kDmcProjectMtl) {
		err = FailReason::BadProject;
		return false;
	}
	if (fwSizeDw == 0 || fwSizeDw > 0x1C00u) {
		err = FailReason::BadPayloadSize;
		return false;
	}
	const uint64_t payloadOff = dmcOff + kDmcHeaderBytes;
	const uint64_t payloadBytes = uint64_t(fwSizeDw) * 4ull;
	if (payloadOff > len || payloadBytes > len - payloadOff) {
		err = FailReason::BadPayloadSize;
		return false;
	}
	if (!isRamRangeAllowed(dmcId, startMmio, static_cast<uint32_t>(payloadBytes))) {
		err = FailReason::MmioOutOfWhitelist;
		return false;
	}
	if (mmioCount == 0 || mmioCount > kMaxMmioCount) {
		err = FailReason::BadMmioCount;
		return false;
	}

	Section tmp = {};
	tmp.present = true;
	tmp.dmcId = dmcId;
	tmp.fwVersion = fwVer;
	tmp.startMmio = startMmio;
	tmp.payloadOff = static_cast<size_t>(payloadOff);
	tmp.fwSizeDwords = fwSizeDw;
	tmp.mmioCount = mmioCount;

	for (uint32_t i = 0; i < mmioCount; ++i) {
		const uint32_t addr = rd32(data, off + 96u + i * 4u);
		const uint32_t val = rd32(data, off + 176u + i * 4u);
		if (!isHandlerMmioAllowed(dmcId, addr)) {
			err = FailReason::MmioOutOfWhitelist;
			return false;
		}
		tmp.mmioAddr[i] = addr;
		tmp.mmioData[i] = val;
	}

	uint32_t h = digest;
	for (uint32_t i = 0; i < fwSizeDw; ++i)
		h = fnv1aUpdate(h, rd32(data, tmp.payloadOff + size_t(i) * 4u));
	digest = h;
	sec = tmp;
	return true;
}

inline int matchScore(uint8_t entryStep, uint8_t entrySub, uint8_t wantStep, uint8_t wantSub) {
	if (entryStep == wantStep && entrySub == wantSub) return 3;
	if (entryStep == wantStep && entrySub == kWildcard) return 2;
	if (entryStep == kWildcard && entrySub == kWildcard) return 1;
	return 0;
}

inline bool parse(const uint8_t *data, size_t len, uint8_t stepping, uint8_t substepping,
                  Parsed &out, State &st) {
	out = {};
	st.parsed = false;
	st.loaded = false;
	st.version = 0;
	st.date = 0;
	st.mainSize = 0;
	st.pipeASize = 0;
	st.mainHandlers = 0;
	st.pipeAHandlers = 0;
	st.handlers = 0;
	st.mainStartMmio = 0;
	st.pipeAStartMmio = 0;
	st.payloadDigest = 0;

	if (!data || len == 0) {
		st.failReason = FailReason::NoFirmware;
		return false;
	}
	if (len < kCssHeaderBytes + kPackageMinBytes) {
		st.failReason = FailReason::TooSmall;
		return false;
	}

	const uint32_t modType = rd32(data, 0);
	const uint32_t cssHdrLen = rd32(data, 4);
	const uint32_t cssHdrVer = rd32(data, 8);
	const uint32_t cssDate = rd32(data, 20);
	const uint32_t cssSizeDw = rd32(data, 24);
	const uint32_t cssVer = rd32(data, 88);

	if (modType != kCssModuleType || cssHdrLen != kCssHeaderDwords || cssHdrVer != kCssHeaderVer) {
		st.failReason = FailReason::BadCssMagic;
		return false;
	}
	if (uint64_t(cssSizeDw) * 4ull != uint64_t(len)) {
		st.failReason = FailReason::BadCssSize;
		return false;
	}
	if ((cssVer >> 16) < 2u || cssVer == 0u) {
		st.failReason = FailReason::BadVersion;
		return false;
	}

	const size_t phOff = kCssHeaderBytes;
	const uint8_t phLenDw = data[phOff + 0];
	const uint8_t phVer = data[phOff + 1];
	const uint32_t numEntries = rd32(data, phOff + 12);
	const uint64_t phBytes = uint64_t(phLenDw) * 4ull;

	if (phVer != kPackageHeaderVer || phBytes < kPackageMinBytes ||
	    phBytes > len - phOff || numEntries == 0u ||
	    uint64_t(numEntries) * kFwInfoBytes > phBytes - kPackageMinBytes) {
		st.failReason = FailReason::BadPackageHeader;
		return false;
	}

	const uint64_t payloadBase = uint64_t(phOff) + phBytes;
	int mainBest = 0, pipeABest = 0;
	uint32_t mainRelDw = 0, pipeARelDw = 0;

	for (uint32_t i = 0; i < numEntries; ++i) {
		const size_t eOff = phOff + kPackageMinBytes + size_t(i) * kFwInfoBytes;
		const uint8_t dmcId = data[eOff + 1];
		const uint8_t eStep = data[eOff + 2];
		const uint8_t eSub = data[eOff + 3];
		const uint32_t relDw = rd32(data, eOff + 4);
		const int score = matchScore(eStep, eSub, stepping, substepping);
		if (score <= 0) continue;
		if (dmcId == kDmcIdMain && score > mainBest) {
			mainBest = score;
			mainRelDw = relDw;
		} else if (dmcId == kDmcIdPipeA && score > pipeABest) {
			pipeABest = score;
			pipeARelDw = relDw;
		}
	}

	if (mainBest == 0) {
		st.failReason = FailReason::MainNotFound;
		return false;
	}

	FailReason err = FailReason::None;
	uint32_t digest = 2166136261u;
	Parsed p = {};
	p.image = data;
	p.imageSize = len;
	p.version = cssVer;
	p.date = cssDate;

	const uint64_t mainOff = payloadBase + uint64_t(mainRelDw) * 4ull;
	if (!parseSection(data, len, kDmcIdMain, mainOff, p.mainSec, err, digest)) {
		st.failReason = err;
		return false;
	}

	if (pipeABest > 0) {
		const uint64_t pipeAOff = payloadBase + uint64_t(pipeARelDw) * 4ull;
		if (!parseSection(data, len, kDmcIdPipeA, pipeAOff, p.pipeASec, err, digest)) {
			st.failReason = err;
			return false;
		}
	}

	p.digest = digest;
	out = p;

	st.version = cssVer;
	st.date = cssDate;
	st.mainSize = p.mainSec.fwSizeDwords * 4u;
	st.pipeASize = p.pipeASec.present ? p.pipeASec.fwSizeDwords * 4u : 0u;
	st.mainHandlers = p.mainSec.mmioCount;
	st.pipeAHandlers = p.pipeASec.present ? p.pipeASec.mmioCount : 0u;
	st.handlers = st.mainHandlers + st.pipeAHandlers;
	st.mainStartMmio = p.mainSec.startMmio;
	st.pipeAStartMmio = p.pipeASec.present ? p.pipeASec.startMmio : 0u;
	st.payloadDigest = digest;
	st.parsed = true;
	st.failReason = FailReason::None;
	return true;
}

template <class WriteMmio>
inline bool emitSection(const Section &sec, const uint8_t *image, size_t imageSize,
                        WriteMmio &&write, uint32_t &writesIssued) {
	if (!sec.present) return true;
	const uint64_t payloadBytes = uint64_t(sec.fwSizeDwords) * 4ull;
	if (!image || sec.payloadOff > imageSize || payloadBytes > imageSize - sec.payloadOff) return false;
	if (!isRamRangeAllowed(sec.dmcId, sec.startMmio, static_cast<uint32_t>(payloadBytes))) return false;
	if (sec.mmioCount == 0 || sec.mmioCount > kMaxMmioCount) return false;
	for (uint32_t i = 0; i < sec.mmioCount; ++i) {
		if (!isHandlerMmioAllowed(sec.dmcId, sec.mmioAddr[i])) return false;
	}

	// Step 1: Disable all 8 Gen12+ event handler slots before overwriting SRAM.
	const uint32_t evtCtlBase = (sec.dmcId == kDmcIdMain) ? kMainEvtCtlBase : kPipeAEvtCtlBase;
	const uint32_t evtHtpBase = (sec.dmcId == kDmcIdMain) ? kMainEvtHtpBase : kPipeAEvtHtpBase;
	for (uint32_t slot = 0; slot < kGen12EvtSlots; ++slot) {
		write(evtCtlBase + slot * 4u, kDmcEvtCtlDisable);
		++writesIssued;
		write(evtHtpBase + slot * 4u, 0u);
		++writesIssued;
	}

	// Step 2: Program SRAM payload words.
	for (uint32_t i = 0; i < sec.fwSizeDwords; ++i) {
		const uint32_t addr = sec.startMmio + i * 4u;
		const uint32_t val = rd32(image, sec.payloadOff + size_t(i) * 4u);
		write(addr, val);
		++writesIssued;
	}

	// Step 3: Program handler MMIO registers (with Pipe A EVT_CTL neutralization).
	for (uint32_t i = 0; i < sec.mmioCount; ++i) {
		const uint32_t val = sanitizeHandlerValue(sec.dmcId, sec.mmioAddr[i], sec.mmioData[i]);
		write(sec.mmioAddr[i], val);
		++writesIssued;
	}
	return true;
}

template <class WriteMmio>
inline bool load(const Parsed &parsed, State &st, WriteMmio &&write) {
	if (!parsed.image || !parsed.mainSec.present) {
		st.loaded = false;
		st.failReason = FailReason::MainNotFound;
		++st.failures;
		return false;
	}
	uint32_t writes = 0;
	if (!emitSection(parsed.mainSec, parsed.image, parsed.imageSize, write, writes) ||
	    !emitSection(parsed.pipeASec, parsed.image, parsed.imageSize, write, writes)) {
		st.loaded = false;
		st.failReason = FailReason::MmioOutOfWhitelist;
		++st.failures;
		return false;
	}
	st.writesIssued = writes;
	st.loaded = true;
	++st.loads;
	st.failReason = FailReason::None;
	return true;
}

template <class WriteMmio>
inline bool parseAndLoad(const uint8_t *data, size_t len, uint8_t stepping, uint8_t substepping,
                         State &st, WriteMmio &&write) {
	Parsed parsed = {};
	if (!parse(data, len, stepping, substepping, parsed, st)) {
		++st.failures;
		return false;
	}
	return load(parsed, st, write);
}

} // namespace xedmc
