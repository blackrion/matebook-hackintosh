// SPDX-License-Identifier: MIT
#define NM_TEXTURE_SIDE 32
#define NM_EDR_SCALE
#define NM_HDR
#include "render_scene.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }
static uint32_t texel(unsigned x, unsigned y) {
    return ((x ^ y) & 1) ? 0xff00ff00u : 0xffff00ffu;
}

static void init_target(void *data) {
    _Float16 *p = data;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        *p++ = (x & 15)/8.f;
        *p++ = (y & 15)/8.f;
        *p++ = ((x ^ y) & 15)/8.f;
        *p++ = 1;
    }
}

static void inputs(uint8_t *image, unsigned draw) {
    (void)draw;
    struct vertex { float pos[4], uv[2]; _Float16 color[4]; };
    for (unsigned i=0; i<4; i++) {
        float u=i&1, v=i>>1;
        struct vertex vert={{2*u-1,1-2*v,0,1},{u,v},{1,1,1,1}};
        memcpy(image+(NM_BUFFER_VA(0)-BASE)+i*sizeof(vert),&vert,sizeof(vert));
    }
    float *matrix = (float *)(image+(NM_BUFFER_VA(2)-BASE));
    for (unsigned i=0; i<4; i++) matrix[i*5] = 1;
    float *uv = (float *)(image+(NM_BUFFER_VA(3)-BASE));
    uv[0] = uv[1] = 1;
    _Float16 *scale = (_Float16 *)(image+(NM_BUFFER_VA(1)-BASE));
    scale[0]=2; scale[1]=0.5;
    *(_Float16 *)(image+(NM_BUFFER_VA(5)-BASE))=0.25;
    _Static_assert(NM_BUFFER_VA(7)+131072 <= BASE+TEX,"LUT overlap");
    _Float16 *lut = (_Float16 *)(image+(NM_BUFFER_VA(7)-BASE));
    // AIR indexes by the unsigned binary16 representation shifted right one.
    for (unsigned i=0; i<32768; i++) {
        uint16_t bits=i*2;
        _Float16 value;
        memcpy(&value,&bits,2);
        if (value >= 0 && value <= 4) {
            lut[i]=value*2;
            lut[32768+i]=value+0.5f;
        }
    }
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned exact=0;
    float worst=0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        unsigned ix=x<32 ? x : 31, iy=y<32 ? y : 31;
        float noise = (ix^iy)&1 ? -0.125f : 0.125f;
        if (!((x|y)&15)) noise=0;
        _Float16 want[4]={(x&15)/4.f+0.5f+noise,(y&15)/4.f+0.5f-noise,
                          ((x^y)&15)/4.f+0.5f+noise,1}, got[4];
        memcpy(got,pixels+2*(y*SIDE+x),sizeof(got));
        for (unsigned c=0; c<4; c++) {
            float diff=fabsf((float)want[c]-(float)got[c]);
            worst=isfinite(diff) ? fmaxf(worst,diff) : INFINITY;
        }
        if (!memcmp(got,want,sizeof(got))) exact++;
        else if (y*SIDE+x-exact<4)
            fprintf(stderr,"(%u,%u) got %g %g %g %g\n",x,y,(double)got[0],(double)got[1],(double)got[2],(double)got[3]);
    }
    printf("QuartzCore edr_scale_lph RGBA16Float exact=%u/65536 max_err=%g\n",exact,worst);
    return surface && !tiled && exact==SIDE*SIDE;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {background,texel,verify,inputs,.draws=1,.init_target=init_target};
    return run_render_scene(argv[argc-1],true,offline,&test,QC_EDR);
}
