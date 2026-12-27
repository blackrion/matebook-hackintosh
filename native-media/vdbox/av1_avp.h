// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
enum { AVP_WORDS = 7+5+212+9+76+4+7+3+2 };
// Offline 64x64 key picture layout only. No executable batch terminator.
size_t av1_avp(uint32_t *out, size_t capacity, uint64_t base, unsigned depth);
