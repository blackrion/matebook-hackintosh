// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { MFX_LONG_WORDS = 314, MFX_SHORT_WORDS = 330 };
size_t mfx_picture(uint32_t *out, size_t capacity, int long_mode, int internal);
