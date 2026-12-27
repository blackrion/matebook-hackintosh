// SPDX-License-Identifier: MIT
#define NM_PRIMITIVES
#include "render_scene.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static bool check(const uint32_t *pixels, const float *depth) {
    unsigned bad = 0, zbad = 0;
    for (unsigned y = 0; y < SIDE; y++) for (unsigned x = 0; x < SIDE; x++) {
        unsigned i = y * SIDE + x;
        bool right = x >= 128, far = y < 64 || y >= 192;
        uint32_t expected = depth ? 0xffff0000u | (!far * 0xff00u) | (!right * 0xffu)
                                  : 0xff000000u | (right * 0xff0000u) | (far * 0xff00u);
        if (pixels[i] != expected && bad++ < 4)
            fprintf(stderr,"(%u,%u) got=%08x expected=%08x\n",x,y,pixels[i],expected);
        if (depth && depth[tile4_index(x,y)] != (far ? 0.75f : 0.25f)) zbad++;
    }
    printf("Indexed UINT16/UINT32 instances=2 MRT RT%d BGRA8 %u/65536\n",depth != NULL,65536-bad);
    if (depth) printf("D32 LESS near then far %u/65536\n",65536-zbad);
    return !bad && !zbad;
}

static bool first(const uint32_t *pixels, bool surface, bool tiled) {
    return surface && !tiled && check(pixels,NULL);
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {.background=background, .verify=first, .draws=2, .verify_mrt=check};
    return run_render_scene(argv[argc-1],false,offline,&test,PRIMITIVES);
}
