// SPDX-License-Identifier: MIT
#define NM_TEXTURE_SIDE 256
#include "render_scene.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static uint32_t texel(unsigned x, unsigned y) {
    return 0xff000000u | x | (y << 8) | (((x ^ y) & 8 ? 224u : 16u) << 16);
}

static void inputs(uint8_t *image, unsigned draw) {
    (void)draw;
    const float quad[][8] = {
        {-1, 1,0,1, 0,0,0,0}, {1, 1,0,1, 1,0,0,0},
        {-1,-1,0,1, 0,1,0,0}, {1,-1,0,1, 1,1,0,0},
    };
    memcpy(image+(NM_BUFFER_VA(0)-BASE),quad,sizeof(quad));
    float *matrix = (float *)(image+(NM_BUFFER_VA(2)-BASE));
    for (unsigned i=0; i<4; i++) matrix[i*5] = 1;
    float *uv = (float *)(image+(NM_BUFFER_VA(3)-BASE));
    uv[0] = uv[1] = 1;
    // AIR buffer 1 contains float2[8], half4[2], half. The first four
    // offsets select bilinear footprints centered at pixel corners.
    float *offsets = (float *)(image+(NM_BUFFER_VA(1)-BASE));
    for (unsigned i=0; i<4; i++) {
        offsets[2*i] = (i&1 ? 0.5f : -0.5f)/SIDE;
        offsets[2*i+1] = (i&2 ? 0.5f : -0.5f)/SIDE;
    }
    ((_Float16 *)(offsets+16))[0] = 0.25f;
    *(_Float16 *)(image+(NM_BUFFER_VA(6)-BASE)) = 1;
}

static int clamp(int x) { return x < 0 ? 0 : x >= SIDE ? SIDE-1 : x; }

// Independent 3x3 separable [1 2 1] tent, evaluated in integer byte space.
static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned exact=0, worst=0, bad=0;
    for (int y=0; y<SIDE; y++) for (int x=0; x<SIDE; x++) {
        unsigned sum[4] = {0};
        for (int j=-1; j<=1; j++) for (int i=-1; i<=1; i++) {
            unsigned w = (i ? 1 : 2)*(j ? 1 : 2);
            uint32_t rgba = texel(clamp(x+i),clamp(y+j));
            for (unsigned c=0; c<4; c++) sum[c] += w*((rgba>>(8*c))&255);
        }
        unsigned err=0;
        for (unsigned c=0; c<4; c++) {
            int expected = (sum[c==3 ? 3 : 2-c]+8)/16;
            int got = (pixels[y*SIDE+x]>>(8*c))&255;
            unsigned diff = abs(got-expected);
            if (diff > err) err=diff;
        }
        if (err > worst) worst=err;
        exact += !err;
        if (err > 1 && bad++ < 4)
            fprintf(stderr,"(%d,%d) got=%08x error=%u\n",x,y,pixels[y*SIDE+x],err);
    }
    printf("QuartzCore blur BGRA8 IOSurface exact=%u/65536 (%.4f%%) max_err=%u LSB over_limit=%u\n",
           exact,100.0*exact/65536,worst,bad);
    return surface && !tiled && !bad;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,texel,verify,inputs,.draws=1};
    return run_render_scene(argv[argc-1],true,offline,&test,QC_FX);
}
