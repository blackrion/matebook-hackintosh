// SPDX-License-Identifier: MIT
// Intel media-driver 8d86c52, Xe_LPM_plus/hw/vdbox/
// mhw_vdbox_{mfx,hcp}_hwcmd_xe_lpm_plus.h (+ MFX .cpp constructors).
// intel_encode.cpp names the corresponding fields for every nonzero DWORD.
#include "encode_pak.h"
#include <string.h>

typedef struct { uint8_t data[64]; unsigned bits; } nal;

static void put(nal *b, unsigned n, unsigned v) {
    while (n-- && b->bits < sizeof b->data * 8) {
        b->data[b->bits/8] |= ((v >> n) & 1) << (7 - b->bits%8);
        b->bits++;
    }
}

static void ue(nal *b, unsigned v) {
    unsigned n = 0;
    for (unsigned t = v+1; t > 1; t >>= 1) n++;
    put(b, 2*n+1, v+1);
}

static void align_one(nal *b) {
    put(b, 1, 1);
    put(b, (8-b->bits%8)%8, 0);
}

static void avc(nal *b, unsigned w, unsigned h, unsigned delta) {
    // H.264 7.3.2.1/2, Baseline, progressive 4:2:0, POC type 0, CAVLC.
    put(b, 32, 1); put(b, 8, 0x67);
    put(b, 24, w*h == 1 ? 0x42c00a : 0x42c034);
    put(b, 4, 15); ue(b, 1); put(b, 1, 0);
    ue(b, w-1); ue(b, h-1); put(b, 4, 12); align_one(b++);
    put(b, 32, 1); put(b, 8, 0x68);
    put(b, 10, 0x338); // ids, CAVLC, POC, slice groups, references, weights
    put(b, 6, 0x3c); align_one(b++);
    // 7.3.3 IDR. No trailing bits before macroblock data.
    put(b, 24, 1); put(b, 8, 0x65);
    ue(b, 0); ue(b, 2); ue(b, 0);
    put(b, 4, 0); ue(b, 0); put(b, 6, 0);
    ue(b, delta); ue(b, 1);
}

static void ptl(nal *b, unsigned ten, unsigned level) {
    put(b, 8, 1+ten); put(b, 32, 1u << (30-ten));
    put(b, 4, 9); put(b, 32, 0); put(b, 12, 0);
    put(b, 8, level);
}

static void ordering(nal *b) {
    put(b, 1, 0); ue(b, 1); ue(b, 0); ue(b, 0);
}

static void hevc(nal *b, unsigned w, unsigned h, unsigned ten, unsigned delta) {
    // H.265 7.3.2.1..3, one temporal layer, CTB 32, TU 4..32, PCM 32.
    unsigned level = w == 64 && h == 64 ? 30 : 186;
    put(b, 32, 1); put(b, 16, 0x4001);
    put(b, 32, 0x0c01ffff); ptl(b, ten, level);
    ordering(b); put(b, 9, 4); align_one(b++);
    put(b, 32, 1); put(b, 16, 0x4201);
    put(b, 8, 1); ptl(b, ten, level);
    ue(b, 0); ue(b, 1); ue(b, w); ue(b, h); put(b, 1, 0);
    ue(b, ten*2); ue(b, ten*2); ue(b, 0); ordering(b);
    ue(b, 0); ue(b, 2); ue(b, 0); ue(b, 3); ue(b, 0); ue(b, 0);
    put(b, 4, 1); put(b, 8, ten ? 0x99 : 0x77);
    ue(b, 2); ue(b, 0); put(b, 1, 1); ue(b, 0); put(b, 5, 0); align_one(b++);
    put(b, 32, 1); put(b, 16, 0x4401);
    put(b, 9, 0x180); put(b, 6, 0x38); put(b, 8, 0xc0);
    put(b, 9, 0xa4); align_one(b++);
    // 7.3.6 IDR_W_RADL, first segment, I, slice_qp_delta, byte_alignment().
    put(b, 32, 1); put(b, 16, 0x2601);
    put(b, 2, 2); ue(b, 0); ue(b, 2); ue(b, delta); align_one(b);
}

static void predicted(nal *b, unsigned hcp, unsigned pos, unsigned delta) {
    if (!hcp) {
        put(b, 24, 1); put(b, 8, 0x41);
        ue(b, 0); ue(b, 0); ue(b, 0); // first MB, P, PPS
        put(b, 4, pos); put(b, 4, (2*pos)&15);
        put(b, 3, 0); // default L0, no reordering, sliding window
        ue(b, delta); ue(b, 1);
    } else {
        put(b, 32, 1); put(b, 16, 0x0201); // TRAIL_R
        put(b, 1, 1); ue(b, 0); ue(b, 1); put(b, 4, pos);
        put(b, 1, 0); // explicit short-term RPS
        ue(b, 1); ue(b, 0); ue(b, 0); put(b, 1, 1); // POC -1, used
        put(b, 1, 0); ue(b, 0); // default L0, five merge candidates
        ue(b, delta); align_one(b);
    }
}

size_t encode_picture(uint32_t *out, size_t capacity, pak_codec codec,
                  unsigned width, unsigned height, unsigned qp, unsigned pos) {
    if (pos > 15 || !out || (unsigned)codec > PAK_MAIN10 || !width || !height ||
        width > 7680 || height > 4320 || qp > 51) return 0;
    const unsigned hcp = codec != PAK_AVC, ten = codec == PAK_MAIN10;
    unsigned w = width/16, h = height/16;
    if (hcp ? (width%32 || height%32) :
        (width%16 || height%16 || w > 256 || h > 255 || w*h > 36864)) return 0;
    unsigned delta = qp > 26 ? 2*(qp-26)-1 : 2*(26-qp);
    nal units[4] = {0};
    uint32_t words[PAK_MAX_WORDS] = {0}, *p = words;
    if (!hcp) {
        avc(units, w, h, delta);
        p[0] = 0x70000003; p[1] = 2 | (1<<4); p += 5;
        p[0] = 0x71000013; p[1] = w*h; p[2] = (w-1) | ((h-1)<<16);
        p[4] = (1<<2) | (1<<4) | (1<<10); p[5] = 0x30000000;
        p[13] = 26 | (pos ? 1<<8 : 0); p[15] = pos<<16; p[14] = 1<<15; p += 21;
    } else {
        hevc(units, width, height, ten, delta);
        p[0] = 0x73800005; p[1] = 1; p += 7;
        p[0] = 0x73900027; p[1] = (width/8-1) | ((height/8-1)<<16);
        p[2] = (2<<2) | (3<<6) | (2<<8) | (2<<10) | (1<<29);
        p[4] = 0x110; p[5] = ten ? 0x12990000 : 0x770000;
        p[34] = 1<<7; p += 41;
    }
    // Flat intra 4x4 reciprocal 65536/16, AVC Y/Cb/Cr or HCP Y.
    p[0] = hcp ? 0x73850020 : 0x70080020;
    for (unsigned i = 0; i < (hcp ? 8u : 24u); i++) p[2+i] = 0x10001000;
    p[1] = pos != 0; // inter 4x4 for P pictures
    p += 34;
    if (pos) {
        p[0] = hcp ? 0x73920010 : 0x71040008; // L0[0], slot zero
        if (hcp) p[2] = 0x8001; // current POC - reference POC = 1
        p += hcp ? 18 : 10;
        memset(units, 0, sizeof units);
        predicted(units+2+hcp, hcp, pos, delta);
    }
    if (!hcp) {
        p[0] = 0x71030009; p[1] = pos ? 0 : 2; p[2] = pos ? 1<<16 : 0; p[3] = (qp<<16) | (1<<27);
        p[5] = h<<16; p[6] = 0xba000; p += 11;
    } else {
        p[0] = 0x7394000b; p[3] = (pos ? 0x03000005 : 0x03000006) | (qp<<6);
        p[4] = 1 | (4<<23); p[6] = 0x10400000; p[7] = 0x704; p += 13;
    }
    _Static_assert(95 + 4*(2+sizeof units[0].data/4) <= PAK_MAX_WORDS, "fragment capacity");
    for (unsigned i = pos ? 2+hcp : 0; i < 3+hcp; i++) {
        unsigned bits = units[i].bits, n = (bits+31)/32;
        if (!bits || bits >= sizeof units[i].data*8) return 0;
        unsigned last = i == 2+hcp;
        // Raw RBSP. Skip Annex B prefix and NAL header during emulation prevention.
        unsigned skip = hcp ? 6 : last ? 4 : 5;
        p[0] = (hcp ? 0x73a20000 : 0x70480000) | n;
        p[1] = (last<<14) | (((bits-1)%32+1)<<8) | (skip<<4) | 8 | (last<<2);
        memcpy(p+2, units[i].data, n*4);
        p += 2+n;
    }
    size_t count = p-words;
    if (count > capacity) return 0;
    memcpy(out, words, count*4);
    return count;
}

size_t encode_pak(uint32_t *out, size_t capacity, pak_codec codec,
                  unsigned width, unsigned height, unsigned qp) {
    return encode_picture(out, capacity, codec, width, height, qp, 0);
}
