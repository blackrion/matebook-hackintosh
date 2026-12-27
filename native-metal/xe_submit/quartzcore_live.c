// SPDX-License-Identifier: MIT
#define NM_TEXTURE_SIDE 256
#include "render_scene.h"

static enum scene_kind kind;
static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static uint32_t texel(unsigned x, unsigned y) {
    return 0xff000000u | x | (y << 8) | ((x ^ y) << 16);
}

static void inputs(uint8_t *image, unsigned draw) {
    (void)draw;
    memset(image + (NM_BUFFER_VA(0) - BASE), 0, sizeof(uint32_t));
}

// The uint shader converts R,G to half, multiplies by half bits 0x1419
// and appends (0,1). Model both roundings independently of the GPU.
static unsigned scale(unsigned x) {
    _Float16 v = (_Float16)(x * (1049.0f / 1048576.0f));
    return (unsigned)((float)v * 255 + 0.5f);
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned bad = 0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        uint32_t expected = kind == QC_UINT ? 0xff000000u | (scale(x)<<16) | (scale(y)<<8) :
                                             0xff000000u | (x<<16) | (y<<8) | (x^y);
        uint32_t got = pixels[y*SIDE+x];
        if (got != expected && bad++ < 4)
            fprintf(stderr,"(%u,%u) got=%08x expected=%08x\n",x,y,got,expected);
    }
    printf("QuartzCore %s BGRA8 IOSurface %u/65536 mismatches=%u\n",
           kind == QC_UINT ? "RG uint" : "RGBA unorm",65536-bad,bad);
    return surface && !tiled && !bad;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,texel,verify,inputs, .draws = 1};
    for (kind=QC_FLOAT; kind<=QC_UINT; kind++)
        if (run_render_scene(argv[argc-1],true,offline,&test,kind)) return 1;
    return 0;
}
