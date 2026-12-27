// SPDX-License-Identifier: MIT
#include "render_scene.h"

// RGBA8 source. Separate gradients and an asymmetric checker distinguish
// transposition, axis reversal, channel routing and incorrect nearest samples.
static uint32_t texel(unsigned x, unsigned y) {
    // Include the original u=43, R8=129 quantization boundary.
    unsigned r = 3 * (x % 85), g = 6 * (y % 32);
    unsigned b = ((x / 7 ^ y / 11) & 1 ? 192 : 12) + 3 * (x / 32 + 4 * (y / 32));
    return r | (g << 8) | (b << 16) | (85u << 24);
}

static uint32_t background(bool tiled) {
    return tiled ? 0xc0000000u | (729 << 20) | (333 << 10) | 96 : 0xff1854bau;
}

// Source alpha 85/255 = 1/3, same factors on all four channels.
// Green tint halves an even integer. Quantize before blending.
static uint32_t composite(unsigned x, unsigned y, bool tiled) {
    uint32_t src = texel(x - 64, 159 - y), dst = background(tiled);
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned max = tiled ? (i == 3 ? 3 : 1023) : 255;
        unsigned shift = tiled ? i * 10 : (i == 3 ? 24 : (2-i) * 8);
        unsigned c = ((src >> (8*i)) & 255) / (i == 1 ? 2 : 1);
        unsigned d = (dst >> shift) & max;
        result |= ((quantize(c,max) + 2*d + 1) / 3) << shift;
    }
    return result;
}

static bool verify(const uint32_t *pixels, bool textured, bool tiled) {
    unsigned inside = 0, outside = 0, bad = 0, written = 0;
    for (int y = 0; y < SIDE; y++) {
        for (int x = 0; x < SIDE; x++) {
            // Screen corners (64,160), (192,160), (64,96). Double pixel
            // centers to evaluate the diagonal with exact integer arithmetic.
            int dx = 2 * x + 1 - 128, dy = 320 - (2 * y + 1);
            bool hit = dx > 0 && dy > 0 && dx + 2 * dy < 256;
            // UNORM8 round((x + 0.5) * 255 / 256), no half-way cases.
            unsigned green = ((2 * x + 1) * 255 + 256) / 512;
            uint32_t expected = hit ? (0xffff0080u | (green << 8)) : SENTINEL;
            if (textured) expected = hit ? composite(x, y, tiled) : background(tiled);
            uint32_t got = pixels[tiled ? tile4_index(x, y) : y * SIDE + x];
            written += got != (textured ? background(tiled) : SENTINEL);
            if (got != expected) {
                if (bad++ < 5) fprintf(stderr, "(%d,%d) got=%08x expected=%08x\n",
                                       x, y, got, expected);
            } else if (hit) inside++;
            else outside++;
        }
    }
    printf("%s: inside=%u/4096 outside=%u/61440 written=%u mismatches=%u\n",
           tiled ? "RGB10A2 Tile4 UMA" : textured ? "BGRA8 linear IOSurface" : "BGRA8 linear UMA", inside, outside, written, bad);
    return !bad && inside == 4096 && outside == 61440;
}

int main(int argc, char **argv) {
    bool textured = argc > 1 && !strcmp(argv[1], "--textured");
    const char *exe = argv[0];
    if (textured) { argv++; argc--; }
    if (argc != 2 && !(argc == 3 && !strcmp(argv[2], "--offline"))) {
        fprintf(stderr, "usage: %s [--textured] library.metallib [--offline]\n", exe);
        return 1;
    }
    const scene test = {background, texel, verify, NULL, .draws = 1};
    return run_scene(argv[1], textured, argc == 3, &test);
}
