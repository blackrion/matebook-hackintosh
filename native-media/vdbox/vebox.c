// SPDX-License-Identifier: MIT
// intel/media-driver 8d86c52 Xe_LPM_plus/hw/mhw_vebox_hwcmd_xe_lpm_plus_next.{h,cpp}
#include "vebox.h"
#include <string.h>

size_t vebox(uint32_t *out, size_t capacity, uint64_t base, ve_format format, bool tiled_input) {
    if (!out || capacity < VEBOX_WORDS || !base || (base & 4095) ||
        base > (1ull << 48) - 8*4096 || (unsigned)format > VE_BGRA8) return 0;
    const unsigned formats[] = {4, 12, 17};
    memset(out, 0, VEBOX_WORDS * sizeof *out);
    out[0] = 0x74020013;
    out[1] = 1 << 19; // single pipe
    for (unsigned i = 0; i < 2; i++) {
        uint32_t *s = out + 21 + i*9;
        bool tiled = i ? !tiled_input : tiled_input;
        unsigned pitch = format == VE_BGRA8 ? 256 : (format == VE_P010 || tiled ? 128 : 64);
        s[0] = 0x74000007;
        s[1] = i;
        s[2] = (63 << 4) | (63 << 18);
        s[3] = (formats[format] << 27) | ((pitch-1) << 3) | (tiled ? 3 : 0);
        if (format != VE_BGRA8) {
            s[3] |= 1 << 20;
            s[4] = 64;
        }
        s[7] = pitch-1;
    }
    uint32_t *convert = out+39;
    convert[0] = 0x74010003;
    convert[1] = (uint32_t)base;
    convert[2] = base >> 32;
    uint64_t dst = base + 4*4096;
    convert[3] = (uint32_t)dst;
    convert[4] = dst >> 32;
    return VEBOX_WORDS;
}
