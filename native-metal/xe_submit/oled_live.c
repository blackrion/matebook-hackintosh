// SPDX-License-Identifier: MIT
#include "render_scene.h"

static uint32_t layer(unsigned x,unsigned y,bool top) {
    unsigned r=top ? 13*x+7*y : 43*x+5*y;
    unsigned g=top ? 17*y+3*x : 11*y+23*x;
    unsigned b=top ? x^y : x+31*y;
    unsigned a=top ? 1+((x/37+y/61)&1) : 3;
    return (a<<30)|((b&1023)<<20)|((g&1023)<<10)|(r&1023);
}

static bool fill(IOSurfaceRef io,bool top) {
    if (!io || IOSurfaceGetBytesPerRow(io)!=4*SIDE || IOSurfaceGetAllocSize(io)<RT_BYTES ||
        IOSurfaceLock(io,0,NULL)) return false;
    uint32_t *p=IOSurfaceGetBaseAddress(io);
    if (p) {
        for (unsigned y=0;y<RT_HEIGHT;y++) for (unsigned x=0;x<SIDE;x++)
            p[y*SIDE+x]=layer(x,y,top);
        cpu_clflush_range(p,RT_BYTES);
    }
    return !IOSurfaceUnlock(io,0,NULL) && p;
}

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }

static bool verify(const uint32_t *pixels,bool surface,bool tiled) {
    unsigned bad=0;
    for (unsigned y=0;y<RT_HEIGHT;y++) for (unsigned x=0;x<SIDE;x++) {
        uint32_t a=layer(x,y,false), b=layer(x,y,true), alpha=b>>30;
        uint32_t expected=3u<<30;
        for (unsigned k=0;k<30;k+=10) {
            unsigned color=((a>>k)&1023)*(3-alpha)+((b>>k)&1023)*alpha;
            expected|=((color+1)/3)<<k;
        }
        uint32_t got=pixels[tile4_index(x,y)];
        if (got!=expected && bad++<4)
            fprintf(stderr,"(%u,%u) got=%08x expected=%08x\n",x,y,got,expected);
    }
    printf("RGB10A2 Tile4 two layers exact=%u/%u\n",SIDE*RT_HEIGHT-bad,SIDE*RT_HEIGHT);
    return surface && tiled && !bad;
}

int main(int argc,char **argv) {
    if (argc!=2) return 1;
    scene test={.draws=1,.background=background,.verify=verify,
                .input=create_target(true),.overlay=create_target(true)};
    int status=!fill(test.input,false) || !fill(test.overlay,true) ||
        run_render_scene(argv[1],true,false,&test,OLED_LAYERS);
    if (test.input) CFRelease(test.input);
    if (test.overlay) CFRelease(test.overlay);
    return status;
}
