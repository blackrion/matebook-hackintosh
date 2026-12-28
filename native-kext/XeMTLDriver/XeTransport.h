// SPDX-License-Identifier: MIT
#pragma once
#include "IOAccel.h"
#include "xe_submit/generic_encoder.h"
#include "compiler/air_to_intel.h"
#include "compiler/air_render.h"

typedef struct { double kernelStart,kernelEnd,gpuStart,gpuEnd; } XeTimes;
void xeMeasure(XeTimes *);

typedef struct {
    const void *indices;
    unsigned count, width, instances;
} XeIndexed;
typedef struct {
    const nm_render_program *producer;
    unsigned cull, winding;
    unsigned x, y, width, height;
    const void *texture, *vertex, *uniform;
    void *second, *depth;
    XeIndexed draws[2];
    unsigned count;
    unsigned video, pitch[2], offset[2], videoBytes;
    bool sky, hdr, quartz, array, analytic;
    unsigned layers;
    const void *indirect;
    const nm_render_program *resolve;
    const void *sdf, *glassUniforms, *opacity;
    void *stencil;
    unsigned reference[2];
} XeDraw;

enum { XeGraphOffset=0x8000, XeGraphInput=0x120000, XeGraphOutput=0x220000 };
size_t xeComposite(uint8_t *, const nm_render_program *);
enum { XeGlassTarget = 0xe2000, XeGlassSync = 0x19000, XeMSAATarget = 0x120000 };
static inline uint64_t argumentVA(unsigned index) {
    return index ? 0x203000000ull : 0x102000000ull;
}
size_t xeVolume(uint8_t *, const nm_render_program *, bool);
size_t xeMSAA(uint8_t *, const nm_render_program *, bool);
size_t xeGlass(uint8_t *, const nm_render_program *, const XeDraw *);
enum { XeHDRTarget = 0x60000, XeQuartzTarget = 0x50000 };
size_t xeHDR(uint8_t *, const nm_render_program *, const void *);
size_t xeQuartz(uint8_t *, const nm_render_program *, const void *);

// Synchronous contract. Resources are retained by the caller until retirement.
typedef struct {
    void *pages;
    size_t length, offset;
} XeBinding;

enum { XeBase=0xfe0000, XeData=0x6000, XeDepth=0x20000, XeRT=0xe0000, XePlane=256*256*4 };
typedef struct {
    bool (*generic)(const nm_pipeline *, const nm_bindings *, const void *, const XeBinding *, unsigned, void *);
    bool (*blit)(XeBinding, XeBinding, unsigned rows, bool srcTile, bool dstTile);
    bool (*available)(void);
    bool (*convert)(const nm_intel_cs_binary_t *, XeBinding, XeBinding, unsigned pitch);
    bool (*column)(const nm_intel_cs_binary_t *, const XeBinding[3]);
    bool (*compute)(const nm_intel_cs_binary_t *, const XeBinding[3], unsigned groups, unsigned layers, const void *indirect);
    bool (*render)(const nm_render_program *, void *pixels, bool tile4, const XeDraw *);
    kern_return_t (*handshake)(XeIdentity *);
    kern_return_t (*exchange)(const XePacket *);
} XeTransport;

extern const XeTransport XeOffline, XePrototype, XeIOAccelerator;
