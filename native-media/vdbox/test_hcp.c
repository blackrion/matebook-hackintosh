// SPDX-License-Identifier: MIT
#include "hevc_hcp.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    uint32_t words[HCP_WORDS];
    for (unsigned depth = 8; depth <= 10; depth += 2) {
        hcp_picture p = {1ull<<32, depth, depth == 8 ? MAIN_BYTES : MAIN10_BYTES};
        assert(!hevc_hcp(words, HCP_WORDS-1, p));
        assert(!hevc_hcp(NULL, HCP_WORDS, p));
        assert(hevc_hcp(words, HCP_WORDS, p) == HCP_WORDS);
        if (fwrite(words, sizeof words, 1, stdout) != 1) return 1;
        p.nal_bytes++;
        assert(!hevc_hcp(words, HCP_WORDS, p));
        p.nal_bytes--;
        p.base++;
        assert(!hevc_hcp(words, HCP_WORDS, p));
        p.base = (1ull<<48)-4096;
        assert(!hevc_hcp(words, HCP_WORDS, p));
        p.base = 0;
        assert(!hevc_hcp(words, HCP_WORDS, p));
        p.base = 4096;
        p.depth = 12;
        assert(!hevc_hcp(words, HCP_WORDS, p));
    }
    return fflush(stdout) != 0;
}
