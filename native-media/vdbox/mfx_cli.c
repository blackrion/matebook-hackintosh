// SPDX-License-Identifier: MIT
#include "xe_lpm.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if ((argc != 2 && argc != 3) || (strcmp(argv[1], "short") && strcmp(argv[1], "long"))) return 2;
    if (argc == 3 && strcmp(argv[2], "internal")) return 2;
    const int long_mode = !strcmp(argv[1], "long");
    uint32_t words[MFX_SHORT_WORDS];
    size_t n = mfx_picture(words, MFX_SHORT_WORDS, long_mode, argc == 3);
    return !n || fwrite(words, 4, n, stdout) != n || fflush(stdout);
}
