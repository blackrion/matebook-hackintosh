// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>

// Plane offsets are relative to the same authorized descriptor. The format
// and tiling must come from its owner, never from the inline MI stream.
enum { XeBGRA8, XeRGB10A2, XeNV12, XeP010, XeRGBA8, XeRGBA16F, XeR16F, XeL008, Xe2C08 };
typedef struct {
    uint64_t width,height,element,pitch,offset;
} XePlaneLayout;
typedef struct {
    unsigned format,planes,tile4;
    uint64_t width,height,bytes;
    XePlaneLayout plane[2];
} XeSurfaceLayout;

static inline bool xeValidSurface(const XeSurfaceLayout *s) {
    if (!s || s->format>Xe2C08 || s->tile4>1 || !s->width || !s->height ||
        s->width>16384 || s->height>16384 || !s->bytes || s->bytes%4096 ||
        s->bytes>512u*1024*1024) return false;
    bool video=s->format==XeNV12 || s->format==XeP010;
    if (s->planes!=(video ? 2u:1u) || (video && ((s->width|s->height)&1))) return false;
    uint64_t end=0;
    for (unsigned i=0;i<s->planes;++i) {
        const XePlaneLayout *p=s->plane+i;
        uint64_t element=video ? (1u<<(i+(s->format==XeP010))):
            s->format==XeRGBA16F ? 8:s->format==XeL008 ? 1:
            (s->format==XeR16F || s->format==Xe2C08) ? 2:4;
        if (p->width!=(s->width>>i) || p->height!=(s->height>>i) ||
            p->element!=element || p->offset<end || p->offset>=s->bytes ||
            p->offset%(s->tile4 ? 4096:64) || p->pitch%(s->tile4 ? 128:64) ||
            p->pitch<p->width*element || p->pitch>262144) return false;
        uint64_t rows=s->tile4 ? (p->height+31)&~31ull:p->height;
        if (rows>(s->bytes-p->offset)/p->pitch) return false;
        end=p->offset+rows*p->pitch;
    }
    return true;
}
