// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
enum { VEBOX_WORDS = 21+9+9+5 };
typedef enum { VE_NV12, VE_P010, VE_BGRA8, VE_RGB10A2 } ve_format;
// Same-format 64x64 offline tiling conversion, in either direction.
size_t vebox(uint32_t *out, size_t capacity, uint64_t base, ve_format format, bool tiled_input);
