// SPDX-License-Identifier: MIT
#ifndef VDBOX_AVC_H
#define VDBOX_AVC_H
#include <stdbool.h>
#include <stdint.h>

// Individual offline fixtures. No batch builder, MFX_WAIT, or submission API.
struct avc_fields {
    uint32_t mode[5], surface[6], buffers[65];
};

static inline bool avc_fields_nv12(struct avc_fields *f, uint32_t w, uint32_t h,
                                   uint32_t pitch, uint32_t uv_row, uint64_t dst) {
    if (!f || !w || !h || (w | h) & 1 || w > 16384 || h > 16384 ||
        pitch < w || pitch > 131072 || uv_row < h || uv_row > 32767 ||
        !dst || (dst & 63) || (dst >> 48)) return false;
    *f = (struct avc_fields){
        // AVC, decode, VLD, short format, post-deblock output.
        .mode = {0x70000003, 2 | (1u << 9)},
        // Reference picture, linear, Y-major walk field, interleaved 4:2:0.
        .surface = {0x70010004, 0, ((h-1) << 18) | ((w-1) << 4),
                    (4u << 28) | (1u << 27) | ((pitch-1) << 3) | 1, uv_row, uv_row},
        // Only the post-deblock address. Attributes and scratch are unresolved.
        .buffers = {0x7002003f, [4] = (uint32_t)dst, [5] = dst >> 32}
    };
    return true;
}
#endif
