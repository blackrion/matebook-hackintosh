// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
enum { AVP_WORDS = 7+5+212+9+76+4+7+3+2 };
// Offline 64x64 key picture layout only. No executable batch terminator.
size_t av1_avp(uint32_t *out, size_t capacity, uint64_t base, unsigned depth);

// Bind the validated lossless Main 10-bit fixture. No generic OBU parsing.
size_t av1_ten_picture(uint32_t *, size_t, uint64_t, const uint8_t *, size_t);
