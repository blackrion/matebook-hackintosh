// SPDX-License-Identifier: MIT
#ifndef MEDIA_MI_H
#define MEDIA_MI_H
#include <stdint.h>
#include <stdbool.h>

// gen120 MI_STORE_DATA_IMM, gen125 MI_FLUSH_DW (PPGTT, qword PostSync).
static inline bool media_batch(uint32_t out[10], uint64_t y, uint64_t uv,
                               uint32_t store, uint64_t post) {
    if (!y || !uv || (y & 3) || (uv & 7) || ((y | uv) >> 48)) return false;
    out[0] = (32u << 23) | 2;
    out[1] = (uint32_t)y;
    out[2] = y >> 32;
    out[3] = store;
    out[4] = (38u << 23) | (1u << 14) | 3;
    out[5] = (uint32_t)uv;
    out[6] = uv >> 32;
    out[7] = (uint32_t)post;
    out[8] = post >> 32;
    out[9] = 10u << 23;
    return true;
}
#endif
