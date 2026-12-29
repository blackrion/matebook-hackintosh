// SPDX-License-Identifier: MIT
// CPU-only. Compare the whole allocation, including padding and untouched tiles.
#include "../XeMTLDriver/TextureTransfer.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

// Independent scalar oracle. Tile bits from low to high: X0..3 Y0..1 X4..5 Y2 X6 Y3..4.
static size_t offset(unsigned x, unsigned y, XeTextureRegion r) {
    if (!r.tile4) return y*r.pitch+x;
    unsigned tile=(y>>5)*r.pitch*32+(x>>7)*4096;
    return tile+(x&15)+((y&3)<<4)+((x&48)<<2)+((y&4)<<6)+((x&64)<<3)+((y&24)<<7);
}

enum { bytes=512*96, guard=13, lineCount=(bytes+2*guard+63)/64 };
_Alignas(64) static uint8_t surface[bytes+2*guard];
static bool flushed[lineCount];

static void record(const void *ptr, unsigned size) {
    size_t start=(const uint8_t *)ptr-surface;
    assert(size && start+size<=sizeof(surface));
    for (size_t i=start/64; i<=(start+size-1)/64; ++i) flushed[i]=true;
}

static void check(XeTextureRegion r, unsigned stride) {
    uint8_t expected[sizeof(surface)], input[bytes], output[bytes];
    bool lines[lineCount]={0};
    memset(flushed,0,sizeof(flushed));
    assert(r.pitch==512 && r.rows*stride<=bytes);
    memset(surface,0x5a,sizeof(surface));
    memcpy(expected,surface,sizeof(surface));
    memset(input,0xa5,bytes);
    memset(output,0xa5,bytes);
    for (unsigned i=0; i<r.rows; ++i) {
        for (unsigned j=0; j<r.widthBytes; ++j) {
            size_t pos=guard+offset(r.xBytes+j,r.y+i,r);
            lines[pos/64]=true;
            expected[pos]=input[i*stride+j]=(uint8_t)(i*37+j*71+j/17);
        }
    }
    xeTextureSpans(surface+guard,r,record);
    assert(!memcmp(lines,flushed,sizeof(flushed)));
    xeTransferRegion(surface+guard,r,input,stride,true);
    assert(!memcmp(surface,expected,sizeof(surface)));
    xeTransferRegion(surface+guard,r,output,stride,false);
    assert(!memcmp(input,output,sizeof(input)) && !memcmp(surface,expected,sizeof(surface)));
}

// Reproduce the previous per-pixel copy and whole-allocation flush for local A/B runs.
static void scalar(uint8_t *base, XeTextureRegion r, unsigned size, uint8_t *user, unsigned bpp, bool write) {
    if (!write) { xeFlushLines(base,size); xeFlushFence(); }
    for (unsigned row=0; row<r.rows; ++row)
        for (unsigned x=0; x<r.widthBytes; x+=bpp)
            xeCopySpan(base+offset(r.xBytes+x,r.y+row,r),user+row*r.widthBytes+x,bpp,write);
    if (write) { xeFlushLines(base,size); xeFlushFence(); }
}

static int compare(const void *a, const void *b) {
    double x=*(const double *)a, y=*(const double *)b;
    return (x>y)-(x<y);
}

static void benchmark(XeTextureRegion r, unsigned bpp) {
    enum { size=2880*1920*4, runs=11 };
    uint8_t *base=aligned_alloc(4096,size), *input=malloc(size), *output=malloc(size);
    assert(base && input && output);
    memset(base,0,size);
    for (unsigned i=0; i<size; ++i) input[i]=(uint8_t)(i*73+i/37);
    double times[2][runs];
    for (unsigned i=0; i<runs+2; ++i) for (unsigned j=0; j<2; ++j) {
        unsigned current=(i+j)%2;
        input[i]++;
        uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (current) {
            xeTransferRegion(base,r,input,r.widthBytes,true);
            xeTransferRegion(base,r,output,r.widthBytes,false);
        } else {
            scalar(base,r,size,input,bpp,true);
            scalar(base,r,size,output,bpp,false);
        }
        uint64_t ns=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start;
        if (i>=2) times[current][i-2]=ns/1000.;
        assert(!memcmp(input,output,r.rows*r.widthBytes));
    }
    for (unsigned i=0; i<2; ++i) qsort(times[i],runs,sizeof(double),compare);
    double old=times[0][runs/2], now=times[1][runs/2];
    printf("%s %ux%u CPU write+read median n=%u %.1f -> %.1f us (%.2fx)\n",
           r.tile4 ? "Tile4":"linear",r.widthBytes/bpp,r.rows,runs,old,now,old/now);
    free(output); free(input); free(base);
}

int main(int argc, char **argv) {
    for (unsigned tiled=0; tiled<2; ++tiled) {
        for (unsigned bpp=1; bpp<=8; bpp*=2) {
            check((XeTextureRegion){3*bpp,31,37*bpp,35,512,tiled},37*bpp+7);
            check((XeTextureRegion){512-bpp,95,bpp,1,512,tiled},bpp);
        }
        check((XeTextureRegion){141,57,22,1,512,tiled},22);
        check((XeTextureRegion){0,0,512,96,512,tiled},512);
        check((XeTextureRegion){0,1,512,31,512,tiled},531);
        if (argc==2 && !strcmp(argv[1],"--bench")) {
            benchmark((XeTextureRegion){84,31,64*4,64,11520,tiled},4);
            benchmark((XeTextureRegion){76,17,640*4,480,11520,tiled},4);
            benchmark((XeTextureRegion){0,0,11520,1920,11520,tiled},4);
        }
    }
    puts("Texture regions: 1/2/4/8-byte pixels, linear and Tile4 boundaries, padding and guards passed");
}
