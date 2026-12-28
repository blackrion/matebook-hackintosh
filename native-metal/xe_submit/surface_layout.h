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
    BASE = 0xfe0000, BATCH = 0, VS_OFFSET = 4096, FS_OFFSET = 8192,
#ifdef NM_GLASS
    STATE = 0x18000, SYNC = 0x19000, TEX = 0x22000,
#elif defined(NM_EDR_SCALE)
    STATE = 16384, SYNC = 20480,
    TEX = 0x30000, // buffer 7 contains two 32768-entry half LUTs
#else
    STATE = 12288, SYNC = 16384,
    TEX = 65536,
#endif
    TEX_SIDE = NM_TEXTURE_SIDE, UPPER_TEX = TEX + TEX_SIDE * TEX_SIDE * 4,
#if defined(NM_GENERIC)
    RT = 0x1e0000,
#elif defined(NM_VOLUME)
    RT = TEX + 8*TEX_SIDE*TEX_SIDE*4,
#elif defined(NM_TEX_ARRAY)
    RT = TEX + 4*TEX_SIDE*TEX_SIDE*4,
#elif defined(NM_MSAA)
    RT = 0x120000, // Tile64 MSS at BASE + 0x20000, four 256 KiB samples
#elif defined(NM_GLASS)
    RT = UPPER_TEX + TEX_SIDE * TEX_SIDE * 8,
#elif defined(NM_HDR)
    RT = 0x60000, // room for both mip levels or the full-size axial texture
#elif defined(NM_STENCIL)
    RT = 0x30000, // one 64 KiB S8 Tile4 plane at Z_OFFSET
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
#ifdef NM_OLED
    SIDE = 2880, RT_HEIGHT = 1920, VIDEO_W = 1920, VIDEO_H = 1080,
#else
    SIDE = 256, RT_HEIGHT = SIDE, VIDEO_W = SIDE, VIDEO_H = SIDE,
#endif
    RT_BYTES = SIDE * RT_HEIGHT * RT_BPP, BYTES = RT + RT_BYTES,
    Z_OFFSET = 0x20000, INDEX_OFFSET = 0xc000, SECOND_SURFACE = 704,
    TABLE = 64, SURFACE = 128, VIEW = 256, CC = 320, BLEND = 384, SOURCE = 448, SAMPLER = 512,
};
#define POST UINT64_C(0xc0ffee123456789a)
#define SENTINEL UINT32_C(0xdeadbeef)

// 128-byte x 32-row Tile4. Each 512-byte block contains two rows of
// four 4x4-pixel cache lines. Return a dword index, not a byte offset.
static inline unsigned tile4_index(unsigned x, unsigned y) {
    unsigned tile = (y / 32) * (SIDE / 32) + x / 32;
    unsigned block = (y % 32 / 8) * 2 + x % 32 / 16;
    unsigned line = (y % 8 / 4) * 4 + x % 16 / 4;
    return tile * 1024 + block * 128 + line * 16 + (y % 4) * 4 + x % 4;
}
