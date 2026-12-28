// SPDX-License-Identifier: MIT
// The bundle carries AIR only. Every M1 invocation recompiles, then uses
// the same native-metal packers that produced the reviewed kernel profiles.
#include "Native.h"
#include "../build/m1_air.inc"
static bool decodeM1(nm_metallib_t *lib,const char *name,nm_air_module_t *module) {
    const nm_metallib_fn_t *fn=nm_metallib_find(lib,name);
    char error[256]={0};
    return fn && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,module,error,sizeof(error));
}
static int compileM1(enum XeStage stage,XeWork *out) {
    if (!out || (stage!=XeComputeStage && stage!=XeRenderStage)) return 0;
    bool compute=stage==XeComputeStage;
    nm_metallib_t lib={0};
    nm_air_module_t mainModule={0},fragment={0};
    nm_render_program render={0};
    nm_intel_cs_binary_t cs={0};
    uint8_t *image=calloc(1,BYTES);
    size_t bytes=0;
    char error[256]={0};
    if (!image || !nm_metallib_parse(compute ? m1_vector:m1_triangle,
        compute ? sizeof(m1_vector):sizeof(m1_triangle),&lib,error,sizeof(error))) goto done;
    if (compute) {
        if (!decodeM1(&lib,"vec_add",&mainModule) ||
            !nm_compile_air_to_intel_cs(&mainModule,32,&cs,error,sizeof(error)) ||
            !cs.validated || !cs.binary_size || cs.binary_size>4096) goto done;
        memcpy(image+VS_OFFSET,cs.binary,cs.binary_size);
        bytes=emit_compute_batch((uint32_t *)image,&cs,BASE+VS_OFFSET,
            address(0,false,RT),address(1,false,RT),address(2,false,RT),BASE+SYNC+8,128,1,0);
    } else {
        if (!decodeM1(&lib,"tri_vs",&mainModule) || !decodeM1(&lib,"tri_fs",&fragment) ||
            !nm_compile_render(&mainModule,&fragment,&render) || !render.validated || render.sampled ||
            render.vs.base.base.program_size>4096 || render.fs.base.program_size>4096) goto done;
        memcpy(image+VS_OFFSET,render.vs_code,render.vs.base.base.program_size);
        memcpy(image+FS_OFFSET,render.fs_code,render.fs.base.program_size);
        XeDraw draw={.width=SIDE,.height=SIDE};
        bytes=encodeDraw(image,&render,false,&draw);
    }
done:
    if (!bytes || bytes>sizeof(out->words) || (bytes&3)) bytes=0;
    if (bytes) {
        memcpy(out->words,image,bytes);
        memcpy(out->code,image+VS_OFFSET,sizeof(out->code));
        out->count=(uint32_t)bytes/4;
    }
    free(image);
    nm_render_dispose(&render);
    nm_intel_cs_binary_dispose(&cs);
    nm_air_module_dispose(&mainModule);
    nm_air_module_dispose(&fragment);
    nm_metallib_dispose(&lib);
    return bytes!=0;
}
const XeNativeAPI *xeNativeAccel(void) {
    static const XeNativeAPI api={1,compileM1,xeNativeRun};
    return &api;
}
