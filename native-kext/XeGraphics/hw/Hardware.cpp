// SPDX-License-Identifier: MIT
#include "Hardware.hpp"
#ifdef KERNEL
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOLib.h>
#endif

namespace xe {
#ifdef KERNEL
// IntelXe.cpp: map BAR0 uncached. Borrowed callbacks expire with Bar0.
Bar0::~Bar0() { if (map) map->release(); }
// Tahoe marks the PCI provider deprecated. A kernel IOKit driver cannot use PCIDriverKit.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
bool Bar0::attach(IOPCIDevice *pci, XeMMIO &io) {
#pragma clang diagnostic pop
    if (!pci || map || pci->configRead32(kIOPCIConfigVendorID) != 0x7d558086) return false;
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
    if (!map || !map->getVirtualAddress() || map->getLength() < 0x390000) return false;
    io = {reinterpret_cast<void *>(map->getVirtualAddress()),
          [](void *p, uint32_t r) -> uint32_t {
              if ((r & 3) || r >= 0x390000) return ~0u;
              return static_cast<volatile uint32_t *>(p)[r/4];
          },
          [](void *p, uint32_t r, uint32_t v) {
              if (!(r & 3) && r < 0x390000) static_cast<volatile uint32_t *>(p)[r/4] = v;
          }, [](unsigned us) { IODelay(us); }};
    return true;
}
#endif

bool XeMMIO::poll(uint32_t r, uint32_t mask, uint32_t target, unsigned us) const {
    for (;;) {
        uint32_t v = read(r);
        if (v == ~0u) return false;
        if ((v & mask) == target) return true;
        if (!us--) return false;
        delayUS(1);
    }
}

// IntelXe/xe_regs.h, xe_probe.cpp::forcewake, xe_force_wake.c.
// MTL uses ACK_GT_MTL on both GTs, with the media GSI relocation.
static constexpr uint32_t media = 0x380000, gtReq = 0xa188, gtAck = 0xdfc;
static constexpr uint32_t renderReq = 0xa278, renderAck = 0xd84;
bool Forcewake::drop(unsigned gt) {
    uint32_t base = gt ? media : 0;
    bool ok = true;
    if (!gt) {
        io.write(renderReq, 0x10000);
        ok = io.poll(renderAck, 1, 0, 50000);
    }
    io.write(base + gtReq, 0x10000);
    failed[gt] = !io.poll(base + gtAck, 1, 0, 50000) || !ok;
    return !failed[gt];
}
bool Forcewake::acquire(unsigned gt) {
    if (gt > 1 || failed[gt] || refs[gt] == ~0u) return false;
    if (refs[gt]) { ++refs[gt]; return true; }
    uint32_t base = gt ? media : 0;
    io.write(base + gtReq, 0x10001);
    bool ok = io.poll(base + gtAck, 1, 1, 50000);
    if (ok && !gt) {
        io.write(renderReq, 0x10001);
        ok = io.poll(renderAck, 1, 1, 50000);
    }
    if (!ok) { drop(gt); return false; }
    refs[gt] = 1;
    return true;
}
bool Forcewake::release(unsigned gt) {
    return gt < 2 && refs[gt] && (--refs[gt] || drop(gt));
}

// IntelXe/guc_abi.h, xe_probe_css.h, xe_m4.h. Read little-endian,
// potentially unaligned CPD entries. MTL GuC 70 and HuC GSC use RSA-3072.
static uint32_t word(const uint8_t *p) {
    uint32_t v;
    __builtin_memcpy(&v, p, sizeof(v));
    return v;
}
bool parseFirmware(const uint8_t *d, uint32_t n, bool huc, Firmware &out) {
    if (!d || n < 128) return false;
    uint32_t off = 0, len = n;
    if (huc) {
        if (word(d) != 0x44504324 || d[10] < 16 || d[10] > n) return false;
        uint32_t count = word(d+4);
        if (count > (n-d[10])/24) return false;
        uint32_t end = d[10] + count*24;
        for (uint32_t i = d[10]; i < end; i += 24) {
            const auto *e = d+i;
            if (__builtin_memcmp(e, "huc_fw", 7)) continue;
            if (off) return false;
            off = word(e+12) & 0x1ffffff;
            len = word(e+16);
            if (off < end || off > n || len < 128 || len > n-off) return false;
        }
        if (!off) return false;
    }
    d += off;
    uint32_t header = word(d+4), total = word(d+24), version = word(d+64);
    if (word(d) != 6 || word(d+16) != 0x8086 || header != 32+96+96+1 ||
        word(d+28) != 96 || word(d+32) != 96 || word(d+36) != 1 || total <= header ||
        (!huc && (((version >> 16) & 255) != 70 || word(d+120) > (64u<<20)))) return false;
    uint64_t upload = 128 + 4ull*(total-header);
    if (upload > len || upload + 384 > n-off) return false;
    out = {off, uint32_t(upload), 384, version};
    return true;
}

// xe_platform.cpp MTL_WOPCM_SIZE, xe_probe_checks.h and xe_m4.h.
// Keep BIOS locks intact. 16K HuC guard, 36K context, 24K GuC overhead.
bool partition(uint32_t guc, uint32_t huc, uint32_t rs, uint32_t ro, Partition &out) {
    constexpr uint32_t top = (4u<<20) - (36u<<10);
    if (!guc || ((rs ^ ro) & 1) || huc > top-16384) return false;
    uint32_t minBase = (huc + 16384 + 16383) & ~16383u;
    uint32_t base = rs & 1 ? ro & ~16383u : minBase;
    if (base < minBase || base >= top) return false;
    uint32_t size = rs & 1 ? rs & ~4095u : (top-base) & ~4095u;
    if (size > top-base || guc + 24576ull > size) return false;
    out = {base, size};
    return true;
}

// xe_probe.cpp GuC DMA phase, xe_regs.h. UOS_RSA_SCRATCH0 points to
// the signature for RSA > 256 bytes. Authentication is performed by HW.
bool uploadGuC(XeMMIO io, const uint8_t *d, uint32_t bytes, uint32_t ggtt) {
    Firmware fw;
    Partition part;
    if (!ggtt || (ggtt & 4095) || !parseFirmware(d, bytes, false, fw) ||
        uint64_t(ggtt)+fw.upload+fw.rsa > 1ull<<32) return false;
    uint32_t rs = io.read(0xc050), ro = io.read(0xc340);
    if (!(rs & 1) || !partition(fw.upload, 0, rs, ro, part) ||
        (io.read(0xc314) & 1)) return false;
    io.write(0xc200, ggtt + fw.upload);
    io.write(0xc300, ggtt);
    io.write(0xc304, 8u<<16);
    io.write(0xc308, 0x2000);
    io.write(0xc30c, 7u<<16);
    io.write(0xc310, fw.upload);
    io.write(0xc314, 0x110011);
    bool done = io.poll(0xc314, 1, 0, 100000);
    io.write(0xc314, 0x100000);
    return done && io.poll(0xc000, 0xff00, 0xf000, 3000000);
}
}
