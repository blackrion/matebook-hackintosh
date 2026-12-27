// SPDX-License-Identifier: MIT
#include "encode_pak.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    uint32_t w[PAK_MAX_WORDS];
    assert(!encode_pak(NULL, PAK_MAX_WORDS, PAK_AVC, 16, 16, 26));
    assert(!encode_pak(w, PAK_MAX_WORDS, (pak_codec)3, 64, 64, 26));
    assert(!encode_pak(w, PAK_MAX_WORDS, PAK_AVC, 7680, 4320, 26));
    assert(encode_pak(w, PAK_MAX_WORDS, PAK_MAIN10, 7680, 4320, 51));
    assert(w[8] == (959 | (539<<16)));
    for (pak_codec k = PAK_AVC; k <= PAK_MAIN10; k++) {
        unsigned side = k ? 64 : 16;
        assert(!encode_pak(w, PAK_MAX_WORDS, k, 0, side, 26));
        assert(!encode_pak(w, PAK_MAX_WORDS, k, side, side-1, 26));
        assert(!encode_pak(w, PAK_MAX_WORDS, k, side, side, 52));
        assert(!encode_pak(w, PAK_MAX_WORDS, k, side, side, UINT32_MAX));
        for (unsigned qp = 0; qp <= 51; ++qp) {
            assert(encode_pak(w, PAK_MAX_WORDS, k, 64, 64, qp));
            assert(((k ? w[85]>>6 : w[63]>>16) & 63) == qp);
            if (!k) assert(w[6] == 16 && w[7] == 0x30003);
        }
        size_t n = encode_pak(w, PAK_MAX_WORDS, k, side, side, 26);
        assert(n == (k ? 122u : 84u));
        assert(!encode_pak(w, n-1, k, side, side, 0));
        assert(fwrite(w, 4, n, stdout) == n);
    }
}
