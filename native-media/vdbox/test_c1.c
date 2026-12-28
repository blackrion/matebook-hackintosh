// SPDX-License-Identifier: MIT
#include "c1_fixture.h"
#include <stdio.h>

int main(void) {
    uint32_t w[MFX_LONG_WORDS + 1];
    assert(!mfx_picture(w, MFX_LONG_WORDS - 1, 1, 0));
    assert(mfx_picture(w, MFX_LONG_WORDS, 1, 0) == MFX_LONG_WORDS);
    tile4_idr(w);
    w[MFX_LONG_WORDS] = 10u << 23;
    return fwrite(w, sizeof w, 1, stdout) != 1 || fflush(stdout);
}
