// SPDX-License-Identifier: MIT
// intel/media-driver 8d86c52 Xe_LPM_plus/hw/vdbox/
// mhw_vdbox_{avp,vdenc}_hwcmd_xe_lpm_plus.h and AVP .cpp constructors.
#include "av1_avp.h"
#include "av1_frame.h"
#include <string.h>

static void address(uint32_t *p, uint64_t va) {
    p[0] = (uint32_t)va;
    p[1] = va >> 32;
}

size_t av1_avp(uint32_t *out, size_t capacity, uint64_t base, unsigned depth) {
    if (!out || capacity < AVP_WORDS || !base || (base & 4095) ||
        base >= (1ull << 48) - 12*4096 || (depth != 8 && depth != 10)) return 0;
    memset(out, 0, AVP_WORDS * sizeof *out);
    uint32_t *mode = out, *surface = mode+7, *pipe = surface+5, *ind = pipe+212;
    uint32_t *pic = ind+9, *seg = pic+76, *tile = seg+4, *bsd = tile+7, *flush = bsd+3;
    mode[0] = 0x71800005;
    mode[1] = 2 << 5; // AV1, decode
    surface[0] = 0x71810003;
    surface[1] = 127;
    surface[2] = ((depth == 8 ? 4u : 13u) << 27) | 64;
    surface[3] = 0xffff;
    // Synthetic pages 0..2 output, 3..5 dummy reference, 6 CDF,
    // 7..10 external BSD/intra rowstores, 11 bitstream.
    const unsigned tile4 = 3 << 13;
    pipe[0] = 0x718200d2;
    for (unsigned i = 0; i < 8; i++) address(pipe+1+2*i, base+3*4096);
    pipe[17] = tile4 | (8 << 1);
    address(pipe+18, base);
    pipe[20] = tile4 | (3 << 1);
    address(pipe+27, base+6*4096);
    pipe[29] = 9 << 1;
    for (unsigned i = 0; i < 4; i++) {
        address(pipe+62+3*i, base+(7+i)*4096);
        pipe[64+3*i] = 9 << 1;
    }
    ind[0] = 0x71830007;
    address(ind+1, base+11*4096);
    ind[3] = 9 << 1;
    address(ind+4, base+12*4096);
    pic[0] = 0x71b0004a;
    pic[1] = 63 | (63 << 16);
    pic[2] = 1 | ((depth == 10) << 3) | (1 << 16) | (1 << 17);
    pic[3] = (1 << 19) | (1 << 22) | (7 << 28); // intra, error resilient, PRIMARY_REF_NONE
    pic[4] = 1 << 10;
    seg[0] = 0x71b20002;
    seg[2] = (1 << 19) | (0xfffu << 20); // lossless, flat matrices
    tile[0] = 0x71950005;
    tile[4] = (1 << 23) | (0x1f << 25) | (1u << 31);
    tile[5] = 1;
    // Same synthetic BSD range for the 10-bit layout, no Main10 stream.
    bsd[0] = 0x71a00001;
    bsd[1] = sizeof av1_obu - 15;
    bsd[2] = 15;
    flush[0] = 0x77800000;
    flush[1] = (1 << 21) | (1 << 6) | (1 << 4);
    return AVP_WORDS;
}

size_t av1_ten_picture(uint32_t *out, size_t capacity, uint64_t base,
                       const uint8_t *obu, size_t bytes) {
    if (!obu || bytes != sizeof av1_ten_obu || memcmp(obu, av1_ten_obu, bytes)) return 0;
    size_t n = av1_avp(out, capacity, base, 10);
    if (!n) return 0;
    // Keep the Intel layout oracle above independent of this stream.
    out[n-4] = (uint32_t)bytes - 18;
    out[n-3] = 18;
    return n;
}
