// SPDX-License-Identifier: MIT
#pragma once
#include "encode_pak.h"

typedef struct { uint64_t base, bytes; } pak_range;
typedef struct {
    pak_codec codec;
    enum { PAK_NV12, PAK_P010 } format;
    unsigned width, height, pitch, uv_row;
    pak_range input, recon[2], output;
    enum { PAK_CBR, PAK_VBR } rate;
    unsigned target_bps, peak_bps, min_qp, max_qp, gop;
} pak_config;

enum { SESSION_WORDS = PAK_MAX_WORDS + 3*5 + 121 + 29 };
// Stateless offline replay, frame is the zero-based ordinal since forced IDR.
// Synthetic addresses only. No allocation, mapping or submission.
size_t pak_frame(uint32_t *out, size_t capacity, const pak_config *cfg,
                 unsigned frame, unsigned qp);
int pak_verify(const uint32_t *words, size_t count, const pak_config *cfg,
               unsigned frame, unsigned qp);
