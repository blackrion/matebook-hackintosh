// SPDX-License-Identifier: MIT
#include <stdint.h>
#include "../../xe_bcs_gen125.h"

// Exercise the same coherent system-memory linear copy as umaBlit(). This
// test uses a single page-aligned transfer smaller than the 14-bit row limit.
extern "C" uint32_t dupimportMtlCopy(uint32_t *packet, uint64_t src, uint64_t dst, uint64_t size) {
    if (!size || size > (64ull << 20) || ((src | dst | size) & 4095)) return 0;
    const XeBcs::Layout mirror = {0, 4096, 4, 1024, XeBcs::chunkRows(size), 4096};
    if (!XeBcs::valid(mirror, size, size, size)) return 0;
    // 7D55: GFX 12.70, uncached MOCS 9. Neither side is local VRAM.
    return XeBcs::encode(packet, 1270, 9, mirror, false, false, dst, src);
}
