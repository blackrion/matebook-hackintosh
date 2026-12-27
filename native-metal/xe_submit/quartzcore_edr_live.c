// SPDX-License-Identifier: MIT
#define NM_TEXTURE_SIDE 256
#define NM_HDR
#include "render_scene.h"
#include <math.h>

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static uint32_t texel(unsigned x, unsigned y) {
    return 0xff000000u | (x&8 ? 255u : 0) | (y&4 ? 0xff00u : 0) |
           ((x^y)&16 ? 0xff0000u : 0);
}

static void inputs(uint8_t *image, unsigned draw) {
    (void)draw;
    // std_vert1_lph attributes 0, 1, 3 packed into a 32-byte record.
    struct vertex { float pos[4], uv[2]; _Float16 color[4]; };
    _Static_assert(sizeof(struct vertex)==32,"vertex stride");
    for (unsigned i=0; i<4; i++) {
        float u=i&1, v=i>>1;
        struct vertex vert={{2*u-1,1-2*v,0,1},{u,v},{2.5,4,0.5,1}};
        memcpy(image+(NM_BUFFER_VA(0)-BASE)+i*sizeof(vert),&vert,sizeof(vert));
    }
    float *matrix = (float *)(image+(NM_BUFFER_VA(2)-BASE));
    for (unsigned i=0; i<4; i++) matrix[i*5] = 1;
    float *uv = (float *)(image+(NM_BUFFER_VA(3)-BASE));
    uv[0] = uv[1] = 1;
    struct { float range[2]; _Float16 outside[4]; } params={{0.25,0.75},{0.5,0.25,1,1}};
    memcpy(image+(NM_BUFFER_VA(1)-BASE),&params,sizeof(params));
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned exact=0;
    float worst=0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        _Float16 want[4]={1.25,1,0.5,1}, got[4];
        if (x>=64 && x<192) {
            want[0] = x&8 ? 2.5 : 0;
            want[1] = y&4 ? 4 : 0;
            want[2] = (x^y)&16 ? 0.5 : 0;
        }
        memcpy(got,pixels+2*(y*SIDE+x),sizeof(got));
        for (unsigned c=0; c<4; c++) {
            float diff = fabsf((float)want[c]-(float)got[c]);
            worst = isfinite(diff) ? fmaxf(worst,diff) : INFINITY;
        }
        if (!memcmp(got,want,sizeof(got))) exact++;
        else if (y*SIDE+x-exact < 4)
            fprintf(stderr,"(%u,%u) got %g %g %g %g\n",x,y,(double)got[0],(double)got[1],(double)got[2],(double)got[3]);
    }
    printf("QuartzCore axial RGBA16Float RT0 exact=%u/65536 max_err=%g\n",exact,worst);
    return surface && !tiled && exact == SIDE*SIDE;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,texel,verify,inputs,.draws=1};
    return run_render_scene(argv[argc-1],true,offline,&test,QC_AXIAL);
}
