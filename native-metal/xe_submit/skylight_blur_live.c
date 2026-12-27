// SPDX-License-Identifier: MIT
#define NM_TEXTURE_SIDE 256
#include "render_scene.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static uint32_t texel(unsigned x, unsigned y) {
    unsigned alpha = ((x * 17 + y * 31) ^ (x * y)) & 255;
    return (alpha << 24) | 0x00335577;
}

static void inputs(uint8_t *image, unsigned draw) {
    (void)draw;
    float *matrix = (float *)(image + (NM_BUFFER_VA(1) - BASE));
    matrix[0] = matrix[5] = matrix[15] = 1;
    matrix[14] = 0.5f;
    for (unsigned i = 0; i < 4; i++) {
        float *attr = (float *)(image + (NM_BUFFER_VA(0) - BASE) + 32*i);
        attr[0] = (i & 1) ? 1 : -1;
        attr[1] = (i & 2) ? -1 : 1;
        attr[4] = (i & 1) ? SIDE : 0;
        attr[5] = (i & 2) ? SIDE : 0;
    }
}

static double alpha(int x, unsigned y) {
    return texel(x < 0 ? 0 : x >= SIDE ? SIDE - 1 : x,y) >> 24;
}

// Expand the AIR helper's six symmetric bilinear pairs into 25 scalar taps.
static double reference(int x, unsigned y) {
    const double weight[] = {0.174674,0.133540,0.0823547,0.0409679,0.0164382,0.00531974};
    const double fraction[] = {0.47959,0.45250,0.42569,0.39931,0.37350,0.34840};
    double value = alpha(x,y) * 0.0934101;
    for (int i = 0; i < 6; i++) {
        int d = 2*i + 1;
        value += weight[i] * ((1-fraction[i]) * (alpha(x-d,y)+alpha(x+d,y)) +
                              fraction[i] * (alpha(x-d-1,y)+alpha(x+d+1,y)));
    }
    return value;
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned bad = 0, exact = 0, max_error = 0;
    for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) {
        uint32_t got = pixels[y*SIDE+x];
        int expected = (int)lround(reference(x,y));
        unsigned error = abs((int)((got >> 8) & 255) - expected);
        if (error > max_error) max_error = error;
        bool other = (got & 0xffff00ffu) != (texel(x,y) >> 24);
        if (!other && !error) exact++;
        if ((other || error > 1) && bad++ < 4)
            fprintf(stderr,"(%d,%d) got=%08x expected=%04x\n",x,y,got,(expected<<8)|(texel(x,y)>>24));
    }
    printf("SkyLight horizontal radius 12 BGRA8 exact=%u/65536 max_error=%u within_1=%u/65536\n",
           exact,max_error,65536-bad);
    return surface && !tiled && !bad;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,texel,verify,inputs,.draws=1};
    return run_render_scene(argv[argc-1],true,offline,&test,BLUR);
}
