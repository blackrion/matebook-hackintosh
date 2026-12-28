// SPDX-License-Identifier: MIT
// Xe_LPM_plus MFX/HCP picture fragments. No encoder walker or execution tail.
#include "encode_session.h"
#include <string.h>

static int layout(const pak_config *c, unsigned qp) {
    if (!c || (unsigned)c->codec > PAK_MAIN10 ||
        c->format != (c->codec == PAK_MAIN10 ? PAK_P010 : PAK_NV12) ||
        !c->width || !c->height || c->width > 7680 || c->height > 4320 ||
        c->pitch < c->width*(1u+(c->format == PAK_P010)) ||
        c->pitch%128 || c->pitch > 131072 || c->uv_row < c->height ||
        c->uv_row%32 || c->uv_row > 32767 || !c->gop || c->gop > 16 ||
        (unsigned)c->rate > PAK_VBR || !c->target_bps || c->target_bps > c->peak_bps ||
        (c->rate == PAK_CBR && c->target_bps != c->peak_bps) ||
        qp < c->min_qp || qp > c->max_qp || c->max_qp > 51) return 0;
    // Tile4: MTL WaAlignYUVResourceToLCU pads the last plane to 64 rows.
    uint64_t bytes = (uint64_t)c->pitch*(c->uv_row + ((c->uv_row+127)/128)*64);
    pak_range r[] = {c->input, c->recon[0], c->recon[1], c->output};
    const uint64_t limit = UINT64_C(1)<<47;
    for (unsigned i = 0; i < 4; i++) {
        if (!r[i].base || r[i].base >= limit || r[i].bytes >= limit-r[i].base ||
            (r[i].base|r[i].bytes)%4096 || r[i].bytes < (i == 3 ? 4096 : bytes))
            return 0;
        for (unsigned j = 0; j < i; j++)
            if (r[i].base < r[j].base+r[j].bytes && r[j].base < r[i].base+r[i].bytes)
                return 0;
    }
    return 1;
}

static void address(uint32_t *p, uint64_t va) {
    p[0] = (uint32_t)va;
    p[1] = (uint32_t)(va>>32);
}

size_t pak_frame(uint32_t *out, size_t capacity, const pak_config *c,
                 unsigned frame, unsigned qp) {
    if (!out || !layout(c, qp)) return 0;
    unsigned pos = frame%c->gop, hcp = c->codec != PAK_AVC;
    unsigned mode = hcp ? 7 : 5;
    uint32_t pic[PAK_MAX_WORDS], buf[SESSION_WORDS] = {0};
    size_t n = encode_picture(pic, PAK_MAX_WORDS, c->codec, c->width, c->height, qp, pos);
    if (!n) return 0;
    memcpy(buf, pic, mode*4);
    uint32_t *p = buf+mode;
    if (!hcp) buf[1] |= 1<<8; // pre-deblock reconstruction
    for (unsigned i = 0; i < (hcp && pos ? 3u : 2u); ++i) {
        if (hcp) {
            p[0] = 0x73810003;
            p[1] = (i == 2 ? 5u : i)<<28 | (c->pitch-1);
            // HevcBasicFeature uses P010 for input and P010VARIANT for recon/refs.
            unsigned format = c->format == PAK_P010 ? (i == 1 ? 13 : 3) : 4;
            p[2] = format<<27 | c->uv_row;
            p[3] = c->uv_row<<16;
            p += 5;
        } else {
            p[0] = 0x70010004; p[1] = i*4;
            p[2] = (c->height-1)<<18 | (c->width-1)<<4;
            p[3] = 0x48000003 | (c->pitch-1)<<3;
            p[4] = p[5] = c->uv_row;
            p += 6;
        }
    }
    p[0] = hcp ? 0x73820077 : 0x70020042;
    address(p+1, c->recon[frame&1].base);
    address(p+(hcp ? 54 : 7), c->input.base);
    if (hcp) p[3] = p[56] = 3<<13;
    if (pos) {
        address(p+(hcp ? 37 : 19), c->recon[1-(frame&1)].base);
        if (hcp) p[53] = 3<<13;
    }
    p += hcp ? 121 : 68;
    p[0] = hcp ? 0x7383001b : 0x70030018;
    unsigned bse = hcp ? 9 : 21;
    address(p+bse, c->output.base);
    address(p+bse+3, c->output.base+c->output.bytes);
    p += hcp ? 29 : 26;
    memcpy(p, pic+mode, (n-mode)*4);
    size_t total = (size_t)(p-buf)+n-mode;
    if (total > capacity) return 0;
    memcpy(out, buf, total*4);
    return total;
}

int pak_verify(const uint32_t *words, size_t count, const pak_config *cfg,
               unsigned frame, unsigned qp) {
    uint32_t expected[SESSION_WORDS];
    if (!words || !count || count > SESSION_WORDS ||
        pak_frame(expected, SESSION_WORDS, cfg, frame, qp) != count) return 0;
    for (size_t i = 0; i < count; ++i)
        if (words[i] != expected[i]) return 0;
    return 1;
}
