// SPDX-License-Identifier: MIT
// Build the fixed ISL layouts independently. Only need the packet
// definitions from xe_live.h, never its standalone connection helpers.
#include "XeTransport.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "xe_submit/xe_live.h"
#pragma clang diagnostic pop
#if defined(NM_HDR) || defined(NM_VOLUME)
#define NM_TEXTURE_SIDE 64
#else
#define NM_TEXTURE_SIDE 256
#endif
#ifdef NM_GRAPH
#include "Graph.inc"
#else
#include "xe_submit/render_batch.h"
#if defined(NM_VOLUME)
_Static_assert(TEX==65536 && RT==0x30000 && STATE==12288 && SYNC==16384,"volume layout");
size_t xeVolume(uint8_t *mem, const nm_render_program *p, bool cube) {
    if (p) return build_batch(mem,p,false,cube ? CUBE : VOLUME,NULL,NULL);
    struct intel_device_info info={0};
    if (!intel_get_device_info_for_build(0x7d55,&info)) return 0;
    info.mem_alignment=4096;
    struct isl_device dev={0};
    isl_device_init(&dev,&info);
    return volume_surface(&dev,mem+STATE,cube,true);
}
#elif defined(NM_GLASS)
_Static_assert(RT == XeGlassTarget && SYNC == XeGlassSync, "Glass binding");
_Static_assert(BASE+SYNC+4096 <= NM_DUAL_BUFFER_VA(1) && NM_DUAL_BUFFER_VA(6)+2 <= BASE+TEX,
               "Glass constants");
size_t xeGlass(uint8_t *mem, const nm_render_program *p, const XeDraw *draw) {
    memcpy(mem + TEX, draw->texture, RT_BYTES);
    if (!draw->analytic) memcpy(mem + UPPER_TEX, draw->sdf, 2 * RT_BYTES);
    memcpy(mem + (NM_DUAL_BUFFER_VA(1) - BASE), draw->glassUniforms, draw->analytic ? 272 : 224);
    memcpy(mem + (NM_DUAL_BUFFER_VA(6) - BASE), draw->opacity, 2);
    return build_batch(mem, p, false, GLASS, NULL, NULL);
}
#elif defined(NM_MSAA)
_Static_assert(RT == XeMSAATarget && SYNC + 4096 <= Z_OFFSET, "Tile64 binding");
size_t xeMSAA(uint8_t *mem, const nm_render_program *p, bool resolve) {
    if (!resolve)
        for (unsigned i = Z_OFFSET; i < RT; i += 4) *(uint32_t *)(mem+i) = 0xff000000;
    return build_batch(mem, p, false, resolve ? RESOLVE : EDGE, NULL, NULL);
}
#elif defined(NM_HDR)
_Static_assert(RT == XeHDRTarget, "HDR binding");
static _Thread_local const uint8_t *levels;
static void upload(uint8_t *base, unsigned pitch, unsigned side, unsigned level) {
    const uint8_t *src = levels + (level ? 64 * 64 * 8 : 0);
    for (unsigned y = 0; y < side; y++)
        memcpy(base + pitch * y, src + side * 8 * y, side * 8);
}
size_t xeHDR(uint8_t *mem, const nm_render_program *p, const void *texture) {
    levels = texture;
    size_t bytes = build_batch(mem, p, false, HDR_MIP, NULL, upload);
    levels = NULL;
    return bytes;
}
#else
_Static_assert(RT == XeQuartzTarget, "Quartz binding");
size_t xeQuartz(uint8_t *mem, const nm_render_program *p, const void *texture) {
    memcpy(mem + TEX, texture, TEX_SIDE * TEX_SIDE * 4);
    // read_surf_frag buffer(0) holds the validated zero mip index.
    memset(mem + (NM_BUFFER_VA(0) - BASE), 0, 4);
    return build_batch(mem, p, false, QC_FLOAT, NULL, NULL);
}
#endif
#endif
