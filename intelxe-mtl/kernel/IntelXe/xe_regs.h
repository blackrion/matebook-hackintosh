// SPDX-License-Identifier: MIT
// Shared BAR0 MMIO register offsets, MI opcodes, and LRC context layout indices
// used by IntelXe.kext (IntelXe.h, lrc.h, IntelXe.cpp) and XeProbe (xe_probe.cpp).
// Pure freestanding C++ (<stdint.h> only) so host tests can include lrc.h cleanly.
#pragma once
#include <stdint.h>

// BAR0 offsets (Linux v7.2 drivers/gpu/drm/xe regs/*.h)
static constexpr uint32_t GMD_ID = 0xd8c;                        // ARCH 31:22, RELEASE 21:14, REVID 5:0
static constexpr uint32_t MEDIA_GT_GSI_OFFSET = 0x380000;
static constexpr uint32_t FORCEWAKE_ACK_RENDER = 0xd84;
static constexpr uint32_t FORCEWAKE_ACK_GT_MTL = 0xdfc;          // Xe2 GT domain ack (graphics_verx100 >= 1270)
static constexpr uint32_t XEHP_TILE_ADDR_RANGE0 = 0x4900;
static constexpr uint32_t GSCPSMI_BASE = 0x880c;
static constexpr uint32_t XEHP_FUSE4 = 0x9114;
static constexpr uint32_t XELP_EU_ENABLE = 0x9134;
static constexpr uint32_t XELP_GT_GEOMETRY_DSS_ENABLE = 0x913c;
static constexpr uint32_t GT_VEBOX_VDBOX_DISABLE = 0x9140;
static constexpr uint32_t XEHP_GT_COMPUTE_DSS_ENABLE = 0x9144;
static constexpr uint32_t GDRST = 0x941c;
static constexpr uint32_t PMINTRMSK = 0xa168;                    // ARAT_EXPIRED_INTRMSK bit 9
static constexpr uint32_t FORCEWAKE_GT = 0xa188;
static constexpr uint32_t FORCEWAKE_RENDER = 0xa278;             // xe_force_wake: XE_FW_RENDER (ack FORCEWAKE_ACK_RENDER)
static constexpr uint32_t GUC_STATUS = 0xc000;                   // AUTH 31:30, MIA 18:16, UKERNEL 15:8, BOOTROM 7:1
static constexpr uint32_t GUC_WOPCM_SIZE = 0xc050;               // SIZE 31:12, LOCKED bit 0
static constexpr uint32_t GUC_SHIM_CONTROL = 0xc064;
static constexpr uint32_t SOFT_SCRATCH0 = 0xc180;
static constexpr uint32_t UOS_RSA_SCRATCH0 = 0xc200;
static constexpr uint32_t DMA_ADDR_0_LOW = 0xc300, DMA_ADDR_0_HIGH = 0xc304;
static constexpr uint32_t DMA_ADDR_1_LOW = 0xc308, DMA_ADDR_1_HIGH = 0xc30c;
static constexpr uint32_t DMA_COPY_SIZE = 0xc310, DMA_CTRL = 0xc314;
static constexpr uint32_t DMA_GUC_WOPCM_OFFSET = 0xc340;         // OFFSET 31:14, VALID bit 0
static constexpr uint32_t GUC_TLB_INV_CR = 0xcee8;
static constexpr uint32_t PVC_GUC_TLB_INV_DESC0 = 0xcf7c, PVC_GUC_TLB_INV_DESC1 = 0xcf80;
static constexpr uint32_t RCU_MODE = 0x14800;
static constexpr uint32_t GU_CNTL = 0x101010;                    // LMEM_INIT bit 7
static constexpr uint32_t GGC_MMIO = 0x108040;
static constexpr uint32_t DSMBASE = 0x1080c0;
static constexpr uint32_t GSMBASE = 0x108100;
static constexpr uint32_t STOLEN_RESERVED = 0x1082c0;
static constexpr uint32_t SG_TILE_ADDR_RANGE0 = 0x1083a0;        // size GB 17:8, offset GB 7:1
static constexpr uint32_t FORCEWAKE_ACK_GT = 0x130044;
static constexpr uint32_t GT_PM_CONFIG = 0x13816c;               // GT_DOORBELL_ENABLE bit 0
static constexpr uint32_t PCODE_SCRATCH0 = 0x138320;             // BOOT_STATUS 3:1 (4 critical, 7 non-critical failure)
static constexpr uint32_t GUC_HOST_INTERRUPT = 0x1901f0;
static constexpr uint32_t VF_SW_FLAG0 = 0x190240;

// MI commands (Linux xe instructions/xe_mi_commands.h, xe_instr_defs.h)
static constexpr uint32_t MI_NOOP = 0u << 23;
static constexpr uint32_t MI_ARB_ON_OFF = 0x8u << 23;
static constexpr uint32_t MI_ARB_ENABLE = 1u;
static constexpr uint32_t MI_BATCH_BUFFER_END = 0xau << 23;
static constexpr uint32_t MI_STORE_DATA_IMM = 0x20u << 23;
static constexpr uint32_t MI_SDI_GGTT = 1u << 22;
static constexpr uint32_t MI_LOAD_REGISTER_IMM = 0x22u << 23;
static constexpr uint32_t MI_LRI_LRM_CS_MMIO = 1u << 19;
static constexpr uint32_t MI_LRI_FORCE_POSTED = 1u << 12;

// LRC context image dword indices (Linux xe regs/xe_lrc_layout.h)
static constexpr uint32_t CTX_CONTEXT_CONTROL = 0x02u + 1u;
static constexpr uint32_t CTX_RING_HEAD = 0x04u + 1u;
static constexpr uint32_t CTX_RING_TAIL = 0x06u + 1u;
static constexpr uint32_t CTX_RING_START = 0x08u + 1u;
static constexpr uint32_t CTX_RING_CTL = 0x0au + 1u;
