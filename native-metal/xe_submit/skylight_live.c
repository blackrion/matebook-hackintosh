// SPDX-License-Identifier: MIT
#include "render_scene.h"

static bool texture;
static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }
static uint32_t texel(unsigned x, unsigned y) {
    return 0xff000000u | x | (y << 8) | ((x ^ y) << 16);
}

static void inputs(uint8_t *image, unsigned draw) {
    (void)draw;
    float *matrix = (float *)(image + (NM_BUFFER_VA(1) - BASE));
    matrix[0] = 1;
    matrix[5] = 0.5f;
    matrix[12] = -0.5f;
    matrix[13] = -0.25f;
    matrix[14] = 0.5f;
    matrix[15] = 1;
    for (unsigned i=0; i<3; i++) {
        float *attr = (float *)(image + (NM_BUFFER_VA(0) - BASE) + 32*i);
        float *pos = attr + (texture ? 0 : 4);
        pos[0] = i == 1;
        pos[1] = i == 2;
        if (texture) {
            attr[4] = pos[0];
            attr[5] = 0.5f * pos[1];
        } else {
            attr[0] = 1;
            attr[1] = 0.5f;
            attr[2] = 0.25f;
            attr[3] = 1;
        }
    }
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned bad = 0, inside = 0;
    for (int y=0; y<SIDE; y++) for (int x=0; x<SIDE; x++) {
        int dx = 2*x+1-128, dy = 320-(2*y+1);
        bool hit = dx > 0 && dy > 0 && dx+2*dy < 256;
        uint32_t expected = SENTINEL;
        if (hit) {
            inside++;
            unsigned u = x-64, v = 159-y;
            expected = texture ? 0xff000000u | (u<<16) | (v<<8) | (u^v) : 0xffff8040u;
        }
        uint32_t got = pixels[y*SIDE+x];
        if (got != expected && bad++ < 4)
            fprintf(stderr,"(%d,%d) got=%08x expected=%08x\n",x,y,got,expected);
    }
    printf("SkyLight %s BGRA8 IOSurface %u/65536 inside=%u outside=%u mismatches=%u\n",
           texture ? "texture" : "color",65536-bad,inside,65536-inside,bad);
    return surface && !tiled && !bad && inside == 4096;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,texel,verify,inputs, .draws = 1};
    if (run_render_scene(argv[argc-1],false,offline,&test,SKYLIGHT)) return 1;
    texture = true;
    return run_render_scene(argv[argc-1],true,offline,&test,SKYLIGHT);
}
