// SPDX-License-Identifier: MIT
// intel/media-driver 8d86c52, Xe_LPM_plus/hw/vdbox/
// mhw_vdbox_{hcp,vdenc}_hwcmd_xe_lpm_plus.h. See intel_hcp.cpp for field oracle.
#include "hevc_hcp.h"
#include <string.h>

static void address(uint32_t *p, uint64_t va) {
    p[0] = (uint32_t)va;
    p[1] = va >> 32;
}

size_t hevc_hcp(uint32_t *out, size_t capacity, hcp_picture pic) {
    if (!out || capacity < HCP_WORDS || !pic.base || (pic.base & 4095) ||
        pic.base >= (1ull << 48) - 0x10000 ||
        (pic.depth != 8 && pic.depth != 10) ||
        pic.nal_bytes != (pic.depth == 8 ? MAIN_BYTES : MAIN10_BYTES)) return 0;

    // Tile4 pitch 128, UV row 64. Three output pages, ten external scratch
    // pages, then two bitstream pages. The IDR has no prior reference.
    const uint32_t tile4 = 3u << 13;
    const uint32_t mode[7] = {0x73800005};
    const uint32_t surface[5] = {0x73810003, 127,
        ((pic.depth == 8 ? 4u : 13u) << 27) | 64, 0xffff};
    uint32_t pipe[121] = {0x73820077};
    address(pipe + 1, pic.base);
    pipe[3] = tile4 | (3 << 1);
    for (unsigned i = 0; i < 10; ++i) {
        address(pipe + 4 + 3*i, pic.base + (3+i)*4096);
        pipe[6 + 3*i] = 9 << 1;
    }
    for (unsigned i = 0; i < 8; ++i) address(pipe + 37 + 2*i, pic.base);
    pipe[53] = tile4 | (8 << 1);
    uint32_t indirect[29] = {0x7383001b, [3] = 9 << 1};
    address(indirect + 1, pic.base + 13*4096);
    address(indirect + 4, pic.base + 15*4096);
    // Min CB 8, CTB 32, TU 4..32, PCM 32, 4:2:0, PCM filtering disabled.
    const uint32_t picture[41] = {0x73900027, 7 | (7 << 16),
        (2 << 2) | (3 << 6) | (2 << 8) | (2 << 10) | (1 << 29), 0, 0x110,
        (pic.depth-1)*0x110000u | (pic.depth-8)*0x09000000u};
    const uint32_t slice[13] = {0x7394000b, 0, 0, 0x03000006 | (26 << 6),
        1 | (4 << 23), 3, 0x10400000};
    const uint32_t bsd[3] = {0x73a00001, pic.nal_bytes, 0};
    const uint32_t flush[2] = {0x77800000, 0x10011};
#define APPEND(a) do { memcpy(out, a, sizeof(a)); out += sizeof(a)/4; } while (0)
    _Static_assert(sizeof mode + sizeof surface + sizeof pipe + sizeof indirect +
        sizeof picture + sizeof slice + sizeof bsd + sizeof flush == HCP_WORDS*4, "HCP size");
    APPEND(mode); APPEND(surface); APPEND(pipe); APPEND(indirect);
    APPEND(picture); APPEND(slice); APPEND(bsd); APPEND(flush);
#undef APPEND
    return HCP_WORDS;
}
