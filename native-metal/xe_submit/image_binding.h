// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Allocation and image ABI shared with clients that do not link the compiler.
typedef struct { uint64_t va, bytes; } nm_range;
typedef enum { NM_BGRA8, NM_RGBA8, NM_RGB10A2, NM_BGRA8_SRGB, NM_RG11B10F,
               NM_RGBA16F, NM_R32F, NM_RG32F, NM_R8, NM_RG8, NM_R16, NM_RG16 } nm_format;
typedef struct {
    nm_range memory;
    unsigned width, height, pitch;
    nm_format format;
    bool tile4;
    unsigned layers; // depth or array length, zero for 2D
    bool msaa4; // Tile64 ARRAY, mutually exclusive with tile4
} nm_image;
