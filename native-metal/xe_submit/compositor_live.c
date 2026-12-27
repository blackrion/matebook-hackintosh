// SPDX-License-Identifier: MIT
#include "render_scene.h"

static bool probe;

static uint32_t background(bool tiled) {
    return tiled ? 0xc0000000u | (729 << 20) | (333 << 10) | 96 : 0xff1854bau;
}

static uint32_t texel(unsigned x, unsigned y) {
    if (probe) {
        unsigned c = x % 32 + 32 * (y % 8);
        return c * 0x010101u | (85u * (1 + y/8%3) << 24);
    }
    unsigned r = 6 * (x % 16), g = 6 * (y % 16);
    unsigned b = ((x / 7 ^ y / 11) & 1 ? 162 : 18);
    return r | (g << 8) | (b << 16) | (170u << 24);
}

static uint32_t foreground(unsigned x, unsigned y) {
    // An independent asymmetric texture on the upper layer.
    return texel(127-x, y ^ 15);
}

static void uniforms(uint8_t *mem, unsigned draw) {
    float layers[][8] = {
        {1,1,0,0, 1,.5,1,.5},
        {1,1,.25,-.125, .5,1,1,1},
    };
    if (probe) layers[0][5] = layers[0][7] = 1;
    if (draw) {
        for (unsigned y = 0; y < TEX_SIDE; y++)
            for (unsigned x = 0; x < TEX_SIDE; x++)
                ((uint32_t *)(mem + TEX))[y*TEX_SIDE+x] = foreground(x,y);
        cpu_clflush_range(mem + TEX, TEX_SIDE*TEX_SIDE*4);
    }
    const float clip[] = {73,109,188,170};
    memcpy(mem + (NM_BUFFER_VA(0)-BASE), layers[draw], sizeof(layers[draw]));
    memcpy(mem + (NM_BUFFER_VA(1)-BASE), clip, sizeof(clip));
}

static uint32_t blend(uint32_t dst, uint32_t src, bool tiled, unsigned layer) {
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned max = tiled ? (i == 3 ? 3 : 1023) : 255;
        unsigned shift = tiled ? i * 10 : (i == 3 ? 24 : (2-i) * 8);
        unsigned c = (src >> (8*i)) & 255;
        if (!probe && (i == 1-layer || (i == 3 && !layer))) c /= 2;
        unsigned d = (dst >> shift) & max;
        unsigned alpha = probe ? (src >> 24) / 85 : layer+1;
        unsigned quantized = quantize(c,max);
        result |= ((quantized * alpha + (3-alpha) * d + 1) / 3) << shift;
    }
    return result;
}

static bool verify(const uint32_t *pixels, bool textured, bool tiled) {
    (void)textured;
    bool seen[3][256] = {{false}};
    unsigned coverage = 0;
    unsigned counts[4] = {0}, bad = 0;
    for (int y = 0; y < SIDE; y++) {
        for (int x = 0; x < SIDE; x++) {
            uint32_t expected = background(tiled);
            unsigned mask = 0;
            for (int layer = 0; layer < (probe ? 1 : 2); layer++) {
                int u = x - 64 - 32*layer, v = 159 + 16*layer - y;
                if (u < 0 || v < 0 || 2*u + 4*v + 3 >= 256 ||
                    x < 73 || y < 109 || x >= 188 || y >= 170) continue;
                expected = blend(expected, layer ? foreground(u,v) : texel(u,v), tiled, layer);
                mask |= 1u << layer;
            }
            counts[mask]++;
            uint32_t got = pixels[tiled ? tile4_index(x,y) : y*SIDE+x];
            if (probe && mask) {
                unsigned src = texel(x-64,159-y), c = src & 255, k = (src >> 24) / 85 - 1;
                if (!seen[k][c]) {
                    seen[k][c] = true;
                    coverage++;
                    if (tiled && c == 129) printf("R8=129 alpha=%u/3 R10=%u\n",k+1,got&1023);
                }
            }
            if (got != expected && bad++ < 8)
                fprintf(stderr, "(%d,%d) layers=%u got=%08x expected=%08x\n",x,y,mask,got,expected);
        }
    }
    if (probe) {
        printf("source/alpha sweep=%u/768\n",coverage);
        if (coverage != 768) return false;
    }
    printf("%s IOSurface matches=%u/65536 background=%u first=%u second=%u overlap=%u\n",
           tiled ? "RGB10A2 Tile4" : "BGRA8", SIDE*SIDE-bad, counts[0],counts[1],counts[2],counts[3]);
    return !bad && counts[0] && counts[1] && (probe || (counts[2] && counts[3]));
}

int main(int argc, char **argv) {
    scene test = {background, texel, verify, uniforms, 2};
    if (argc != 2 && !(argc == 3 && !strcmp(argv[2],"--offline"))) return 1;
    if (run_scene(argv[1], true, argc == 3, &test)) return 1;
    probe = true;
    test.draws = 1;
    return run_scene(argv[1], true, argc == 3, &test);
}
