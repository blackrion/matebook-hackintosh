// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Offline only. Fixed 64x64 I_PCM model, one NAL (including two-byte header).
enum { HCP_WORDS = 221, MAIN_BYTES = 6157, MAIN10_BYTES = 7693 };
typedef struct {
    uint64_t base; // synthetic 48-bit arena, never mapped
    uint32_t depth, nal_bytes;
} hcp_picture;
size_t hevc_hcp(uint32_t *out, size_t capacity, hcp_picture pic);
