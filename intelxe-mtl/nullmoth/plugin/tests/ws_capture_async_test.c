// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "../nvmtl_rp_deps.h"

int main(void)
{
    for (unsigned mask = 0; mask < 512; ++mask) {
        for (unsigned a = 7; a <= 8; ++a) for (unsigned b = 7; b <= 8; ++b) {
            int skip = nvmtl_capture_async_ok(mask & 1 ? 0x8086 : 0x10de, mask & 2,
                mask & 4, mask & 8, mask & 16, mask & 32, mask & 64, mask & 128, a, b, mask & 256);
            // Bits 6/7: direct publication or a successful host-page copy. Neither
            // a scan-only fold nor CPU readback after mark release qualifies.
            assert(skip == ((mask & 319) == 319 && (mask & 192) && (a == 8 || b == 8)));
        }
    }
    puts("capture async: 2048 cases passed");
}
