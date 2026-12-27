// SPDX-License-Identifier: MIT
#define NM_HDR
#define NM_TEXTURE_SIDE 64
#include "render_scene.h"
#include <math.h>

static float value(unsigned x, unsigned y, unsigned level) {
    // Integer L1 endpoints keep all bilinear and trilinear results exact in binary16.
    return level ? 4.0f + ((x ^ y) & 1) : 2.5f - ((x + 3*y) % 5)*0.25f;
}

static void fill_level(uint8_t *base, unsigned pitch, unsigned side, unsigned level) {
    for (unsigned y=0; y<side; y++)
        for (unsigned x=0; x<side; x++)
            ((_Float16 *)(base+y*pitch))[4*x] = value(x,y,level);
}

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static float sample(float u, float v, unsigned level) {
    int n = TEX_SIDE >> level;
    float x = fminf(n-1,fmaxf(0,u*n-0.5f)), y = fminf(n-1,fmaxf(0,v*n-0.5f));
    unsigned i=x, j=y;
    float dx=x-i, dy=y-j;
    return (1-dy)*((1-dx)*value(i,j,level)+dx*value(i+1,j,level)) +
           dy*((1-dx)*value(i,j+1,level)+dx*value(i+1,j+1,level));
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned exact=0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        float u=(x+0.5f)/SIDE, v=(y+0.5f)/SIDE;
        float a=sample(u,v,0), b=sample(u,v,1);
        _Float16 want[4]={a,b,sample(u+0.5f/TEX_SIDE,v+0.5f/TEX_SIDE,0),(a+b)*0.5f};
        _Float16 got[4];
        memcpy(got,pixels+2*(y*SIDE+x),sizeof(got));
        if (!memcmp(got,want,sizeof(got))) exact++;
        else if (y*SIDE+x-exact < 4)
            fprintf(stderr,"(%u,%u) got %g %g %g %g want %g %g %g %g\n",x,y,
                (double)got[0],(double)got[1],(double)got[2],(double)got[3],
                (double)want[0],(double)want[1],(double)want[2],(double)want[3]);
    }
    printf("RGBA16Float LOD 0/1, half texel, LOD 0.5 exact=%u/65536\n",exact);
    return surface && !tiled && exact == SIDE*SIDE;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {.background=background,.verify=verify,.draws=1,.fill_level=fill_level};
    return run_render_scene(argv[argc-1],true,offline,&test,HDR_MIP);
}
