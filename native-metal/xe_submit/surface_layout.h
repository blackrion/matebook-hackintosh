// SPDX-License-Identifier: MIT
#pragma once
#include "intel/isl/isl.h"
#include "xe_live.h"

#ifndef NM_TEXTURE_SIDE
#define NM_TEXTURE_SIDE 128
#endif
typedef void (*level_writer)(uint8_t *base, unsigned pitch, unsigned side, unsigned level);

// One private PPGTT. Place the RT last, on a 1 MiB boundary for Tile4.
enum {
    BASE = 0xfe0000, BATCH = 0, VS_OFFSET = 4096, FS_OFFSET = 8192, STATE = 12288,
    SYNC = 16384, TEX = 65536, TEX_SIDE = NM_TEXTURE_SIDE, UPPER_TEX = TEX + TEX_SIDE * TEX_SIDE * 4,
#ifdef NM_HDR
    RT = 0x60000, // room for both mip levels or the full-size axial texture
#elif defined(NM_PRIMITIVES)
    RT = 0x60000, // 0x20000..0x5ffff holds D32 Tile4
#elif defined(NM_TWO_LAYERS)
    RT = UPPER_TEX + 1024 * 1024, // preserve Tile4 alignment
#else
    RT = UPPER_TEX,
#endif
    UPPER_TABLE = 576, UPPER_SOURCE = 640, UPPER_VS = 20480, UPPER_FS = 24576,
#ifdef NM_HDR
    RT_BPP = 8,
#else
    RT_BPP = 4,
#endif
    SIDE = 256, RT_BYTES = SIDE * SIDE * RT_BPP, BYTES = RT + RT_BYTES,
    Z_OFFSET = 0x20000, INDEX_OFFSET = 0xc000, SECOND_SURFACE = 704,
    TABLE = 64, SURFACE = 128, VIEW = 256, CC = 320, BLEND = 384, SOURCE = 448, SAMPLER = 512,
};
#define POST UINT64_C(0xc0ffee123456789a)
#define SENTINEL UINT32_C(0xdeadbeef)
