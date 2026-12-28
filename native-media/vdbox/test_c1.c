// SPDX-License-Identifier: MIT
// Offline only. Synthetic VA, no queue, no device. Model the conditional
// Linux IDR patch sequence independently of the Intel bitfield oracle.
#include "xe_lpm.h"
#include <assert.h>
#include <stdio.h>

static uint32_t patch(uint32_t word, unsigned index) {
    return (word & ~0x7eu) | (index << 1);
}

int main(void) {
    uint32_t w[MFX_LONG_WORDS + 1];
    assert(!mfx_picture(w, MFX_LONG_WORDS - 1, 1, 0));
    assert(mfx_picture(w, MFX_LONG_WORDS, 1, 0) == MFX_LONG_WORDS);
    uint32_t *surface = w + 7, *pipe = surface + 6, *ind = pipe + 68;
    uint32_t *bsp = ind + 26, *dmv = bsp + 10 + 10 + 21 + 4*18;
    assert(surface[0] == 0x70010004 && pipe[0] == 0x70020042 && dmv[0] == 0x71020045);
    // Synthetic two-tile allocation at pages 9..10. Pages 2..8 remain
    // reserved for scratch, input and DMV. U and V share row 32.
    surface[3] = (4u<<28) | (1u<<27) | (127u<<3) | 3;
    surface[4] = surface[5] = 4096 / 128;
    enum { output = 3, internal = 9, stream = 9, legacy = 9 };
    pipe[1] = 9 * 4096;
    pipe[3] = patch(legacy, output);
    pipe[15] = pipe[18] = patch(0, internal);
    for (unsigned i = 0; i < 16; ++i) {
        pipe[19 + 2*i] = pipe[1];
        pipe[18] = patch(pipe[18], output); // still points at external deblock
    }
    pipe[51] = legacy; // direct assignment after the last reference
    ind[3] = patch(0, stream);
    bsp[3] = bsp[6] = dmv[33] = dmv[36] = patch(0, internal);
    w[MFX_LONG_WORDS] = 10u << 23;
    return fwrite(w, sizeof w, 1, stdout) != 1 || fflush(stdout);
}
