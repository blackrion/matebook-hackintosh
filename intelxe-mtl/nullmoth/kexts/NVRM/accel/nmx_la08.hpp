// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

// QuartzCore uses LA08 for single-plane RG8 render targets. The linear
// SURFACE_VRAM mirror copies whole pages with the original byte pitch. It
// requires no texel conversion. Never feed cpp=2 to a typed or Tile4 blit.
template<class Layout>
static inline bool nmxLinearLA08(const Layout &layout, unsigned format, uint64_t width,
                                uint64_t height, uint64_t pitch, uint64_t storage) {
    if (format != 0x4c413038u || layout.modifier || layout.cpp || layout.width ||
        layout.height || layout.pitch || layout.linPitch) return false;
    if (!width || !height || width > 16384 || height > 16384 ||
        pitch < width * 2 || (pitch & 1) || pitch > (1u << 18)) return false;
    return ((pitch * height + 4095) & ~4095ull) == storage;
}
