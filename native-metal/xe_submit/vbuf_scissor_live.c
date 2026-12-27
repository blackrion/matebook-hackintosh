// SPDX-License-Identifier: MIT
#include "render_scene.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static void vertices(uint8_t *image, unsigned draw) {
    (void)draw;
    // Oversized triangle covers even the pixels just outside all four edges.
    // R,G interpolate to the pixel center divided by 256.
    const float data[][8] = {
        {-1, 1,0,0, 0,0,1,1},
        { 3, 1,0,0, 2,0,1,1},
        {-1,-3,0,0, 0,2,1,1},
    };
    memcpy(image + (NM_BUFFER_VA(0) - BASE),data,sizeof(data));
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned bad = 0, inside = 0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        bool hit = x >= 37 && x < 213 && y >= 29 && y < 197;
        inside += hit;
        // round((x + .5) * 255 / 256) == x throughout [0,255].
        uint32_t expected = hit ? 0xff0000ffu | x<<16 | y<<8 : SENTINEL;
        if (pixels[y*SIDE+x] != expected && bad++ < 4)
            fprintf(stderr,"(%u,%u) got=%08x expected=%08x\n",x,y,pixels[y*SIDE+x],expected);
    }
    printf("VF scissor BGRA8 IOSurface %u/65536 inside=%u outside=%u mismatches=%u\n",
           65536-bad,inside,65536-inside,bad);
    return surface && !tiled && !bad;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,NULL,verify,vertices,.draws=1};
    return run_render_scene(argv[argc-1],false,offline,&test,VBUF);
}
