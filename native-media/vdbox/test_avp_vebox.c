// SPDX-License-Identifier: MIT
#include "av1_avp.h"
#include "vebox.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    const uint64_t base = 1ull << 32;
    uint32_t words[AVP_WORDS+1] = {0xabcdef};
    assert(!av1_avp(words, AVP_WORDS-1, base, 8));
    assert(!av1_avp(words, AVP_WORDS, base, 12));
    assert(!vebox(words, VEBOX_WORDS-1, base, VE_NV12, false));
    assert(!vebox(words, VEBOX_WORDS, base, (ve_format)3, true));
    const uint64_t bad[] = {0, base+1, (1ull<<48)-4096, UINT64_MAX};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        assert(!av1_avp(words, AVP_WORDS, bad[i], 10));
        assert(!vebox(words, VEBOX_WORDS, bad[i], VE_P010, true));
    }
    assert(words[0] == 0xabcdef);
    for (unsigned depth = 8; depth <= 10; depth += 2) {
        assert(av1_avp(words, AVP_WORDS, base, depth) == AVP_WORDS);
        assert(!words[AVP_WORDS]);
        assert(fwrite(words, 4, AVP_WORDS, stdout) == AVP_WORDS);
    }
    for (ve_format f = VE_NV12; f <= VE_BGRA8; f++) {
        for (unsigned direction = 0; direction < 2; direction++) {
            words[VEBOX_WORDS] = 0xabcdef;
            assert(vebox(words, VEBOX_WORDS, base, f, direction) == VEBOX_WORDS);
            assert(words[VEBOX_WORDS] == 0xabcdef);
            assert(fwrite(words, 4, VEBOX_WORDS, stdout) == VEBOX_WORDS);
        }
    }
    return fflush(stdout) != 0;
}
