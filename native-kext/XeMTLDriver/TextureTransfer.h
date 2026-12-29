// SPDX-License-Identifier: MIT
#pragma once
#include <cpuid.h>
#include <immintrin.h>
#include <stdbool.h>
#include <string.h>
#include "../XeGraphics/core/Cache.h"

// Validated 2D region within one plane. Horizontal coordinates are bytes.
typedef struct {
    unsigned xBytes, y, widthBytes, rows, pitch;
    bool tile4;
} XeTextureRegion;

static inline size_t xeTile4Offset(unsigned x, unsigned y, unsigned pitch) {
    return ((y/32)*(pitch/128)+x/128)*4096 + ((y%32)/8*2+x%128/64)*512 +
           ((y%8)/4*4+x%64/16)*64 + y%4*16 + x%16;
}

__attribute__((target("clflushopt")))
static void xeFlushOptLines(const void *address, unsigned bytes) {
    uintptr_t start=(uintptr_t)address;
    for (uintptr_t p=start & ~(uintptr_t)63; p<start+bytes; p+=64)
        _mm_clflushopt((const void *)p);
}

typedef void (*XeFlushSpan)(const void *, unsigned);

static inline XeFlushSpan xeUserFlusher(void) {
    unsigned a,b,c,d;
    return __get_cpuid_count(7,0,&a,&b,&c,&d) && (b & bit_CLFLUSHOPT) ? xeFlushOptLines : xeFlushLines;
}

static inline void xeTextureSpans(uint8_t *base, XeTextureRegion r, XeFlushSpan flush) {
    if (r.widthBytes==r.pitch && (!r.tile4 || (r.y%32==0 && r.rows%32==0))) {
        flush(base+r.y*r.pitch,r.rows*r.pitch);
    } else if (r.tile4) {
        // Each 16x4 block is contiguous. Clip the first and last byte so an
        // unaligned mapping cannot pull an adjacent cache line into the flush.
        unsigned endX=r.xBytes+r.widthBytes, endY=r.y+r.rows;
        for (unsigned y=r.y & ~3u; y<endY; y+=4) {
            unsigned top=y<r.y ? r.y : y, bottom=y+4>endY ? endY : y+4;
            for (unsigned x=r.xBytes & ~15u; x<endX; x+=16) {
                unsigned left=x<r.xBytes ? r.xBytes : x, right=x+16>endX ? endX : x+16;
                flush(base+xeTile4Offset(left,top,r.pitch), (bottom-top-1)*16+right-left);
            }
        }
    } else {
        for (unsigned row=0; row<r.rows; ++row)
            flush(base+(r.y+row)*r.pitch+r.xBytes,r.widthBytes);
    }
}

static inline void xeFlushRegion(uint8_t *base, XeTextureRegion r) {
    xeTextureSpans(base,r,xeUserFlusher());
    xeFlushFence();
}

static inline void xeCopySpan(uint8_t *texture, uint8_t *user, size_t bytes, bool write) {
    if (write) memcpy(texture,user,bytes);
    else memcpy(user,texture,bytes);
}

static inline void xeTransferRegion(uint8_t *base, XeTextureRegion r, uint8_t *pixels, size_t stride, bool write) {
    if (!write) xeFlushRegion(base,r);
    if (!r.tile4 && r.widthBytes==r.pitch && stride==r.pitch) {
        xeCopySpan(base+r.y*r.pitch,pixels,r.rows*stride,write);
    } else {
        for (unsigned row=0; row<r.rows; ++row) {
            uint8_t *user=pixels+row*stride;
            unsigned y=r.y+row;
            if (!r.tile4) {
                xeCopySpan(base+y*r.pitch+r.xBytes,user,r.widthBytes,write);
                continue;
            }
            for (unsigned i=0; i<r.widthBytes;) {
                unsigned x=r.xBytes+i, n=16-x%16;
                if (n>r.widthBytes-i) n=r.widthBytes-i;
                xeCopySpan(base+xeTile4Offset(x,y,r.pitch),user+i,n,write);
                i+=n;
            }
        }
    }
    if (write) xeFlushRegion(base,r);
}
