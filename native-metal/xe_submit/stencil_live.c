// SPDX-License-Identifier: MIT
#define NM_STENCIL
#include "render_scene.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }
static bool inside(unsigned x, unsigned y) {
    return x >= 64 && x < 192 && y >= 64 && y < 192;
}

static bool check_s8(const uint8_t *s) {
    unsigned exact = 0;
    // Four adjacent S8 samples occupy a dword, two 128-byte tiles per row.
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        unsigned offset = 4*tile4_index(x/4,y%32) + (y/32)*2*4096 + x%4;
        exact += s[offset] == (inside(x,y) ? 0x5a : 0);
    }
    printf("Tile4 S8 exact=%u/65536\n",exact);
    return exact == SIDE*SIDE;
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned exact = 0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++)
        exact += pixels[y*SIDE+x] == (inside(x,y) ? 0xffff00ffu : SENTINEL);
    printf("Stencil EQUAL BGRA8 exact=%u/65536\n",exact);
    return surface && !tiled && exact == SIDE*SIDE;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {.background=background,.verify=verify,.draws=2,.verify_stencil=check_s8};
    return run_render_scene(argv[argc-1],false,offline,&test,STENCIL);
}
