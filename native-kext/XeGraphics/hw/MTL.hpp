// SPDX-License-Identifier: MIT
#pragma once
#include "Owner.hpp"
namespace xe::mtl {
// Exclusive, initially empty GSM window supplied by the boot owner.
// Offsets relative to that reservation, never absolute GPU addresses.
enum Slot : unsigned { CSS, CT, ADS, Render, Compute, DPT, StampPage, MediaADS, MediaCT, PowerPages, Linear, Count };
constexpr unsigned page = 4096, contextBytes = 14*page, ringBytes = 4*page;
// BCS0 uses a two-page context behind the CCS0 allocation in the
// reserved 128 KiB slot. The two ring heads and tails are independent.
constexpr unsigned copyOffset=ringBytes+contextBytes, copyBytes=ringBytes+2*page;
constexpr unsigned dptBytes = 128*60*8, pixelBytes = 90*60*page;
constexpr unsigned linearBase=(0x2597000+Contexts::capacity*Contexts::stride+65535)&~65535u;
constexpr unsigned offset[] = {0, 0x400000, 0x500000, 0x1500000, 0x1520000, 0x1540000, 0x1570000, 0x1571000, 0x2571000, 0x2595000, linearBase, linearBase+pixelBytes};
static_assert(offset[Count]<=64u*1024*1024);
// Wa_22016122933: the 13.00 media GuC shares uncached ADS, CT and SLPC
// pages. Append its 8 KiB SLPC page to CT, keeping GT0 clients at +0x2597000.
constexpr bool uncached(Slot s) { return s==MediaADS || s==MediaCT || s==Linear; }
static_assert(offset[PowerPages]-offset[MediaCT]==sizeof(CTMemory)+2*page);
static_assert(copyOffset+copyBytes<=offset[DPT]-offset[Compute]);
constexpr uint64_t ggttTop=0xfee00000ull;
struct Window {
    volatile uint64_t *gsm;
    uint32_t base, bytes;
    using Page=uint64_t (*)(Block,unsigned);
    Page pageOf=nullptr;
    uint32_t address(Slot s) const { return base + offset[s]; }
    bool valid() const;
    bool change(Slot, Block, bool install) const;
};
bool pciReady(uint32_t id, uint16_t command, uint64_t bar2Bytes);
uint64_t pte(uint64_t pa, unsigned pat);
bool tile4(Block table, Block pixels, unsigned pitch, Window::Page pageOf=nullptr);
bool lrc(Block storage, uint32_t ring, uint64_t root, unsigned engine,
         uint32_t head, uint32_t tail, uint32_t &descriptor);

// IntelXe/guc_abi.h, xe_guc_fwif.h and xe_guc_ads.c, GuC 70.53.0.
struct guc_mmio_reg_state { uint32_t address; uint16_t count, reserved; };
struct guc_ads {
    guc_mmio_reg_state state[16][32];
    uint32_t pad, policies, system, reserved, control, golden[16], engineSize[16];
    uint32_t priv, um, capture[2][16], classes[2][16], global[2], wa[3], spare[11];
};
struct guc_policies { uint32_t depth[16], promote, valid, maxWork, flags, spare[4]; };
struct guc_gt_system_info { uint8_t map[16][32]; uint32_t masks[16], generic[16]; };
struct AdsBlob {
    guc_ads header;
    guc_policies policy;
    guc_gt_system_info info;
    uint8_t usage[16][32][32], um[128];
};
static_assert(sizeof(guc_ads)==4572 && sizeof(guc_policies)==96 && sizeof(guc_gt_system_info)==640);
constexpr unsigned regsetOffset=(sizeof(AdsBlob)+page-1)&~(page-1), privateOffset=regsetOffset+page;
constexpr unsigned goldenBytes=2*page+2*contextBytes;
struct GuCRegister { uint32_t offset, value, flags, mask; };
static_assert(sizeof(GuCRegister)==16 && 20*sizeof(GuCRegister)<=page);
void adsRegsets(Block,uint32_t address,uint32_t dssMask);
bool ads(Block, uint32_t address, unsigned privateBytes, uint32_t golden);
bool reset(XeMMIO);
bool parameters(XeMMIO, unsigned upload, uint32_t ads, uint8_t revision, uint32_t hwsp, bool media=false);
}
