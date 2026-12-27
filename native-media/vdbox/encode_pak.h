// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

enum { PAK_MAX_WORDS = 176 };
typedef enum { PAK_AVC, PAK_MAIN, PAK_MAIN10 } pak_codec;
// CPU-only picture/slice fragments. No addresses, objects or execution tail.
size_t encode_pak(uint32_t *out, size_t capacity, pak_codec codec,
                  unsigned width, unsigned height, unsigned qp);
