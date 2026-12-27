// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/air_render.h"
#include "render_batch.h"
#include "surface_submit.h"
#include "../air/direct.h"

static bool decode_stage(const char *path, const char *name, nm_air_module_t *m, const uint8_t *hash) {
    FILE *f = fopen(path,"rb");
    if (!f) return false;
    if (fseek(f,0,SEEK_END)) { fclose(f); return false; }
    long len = ftell(f);
    rewind(f);
    uint8_t *bytes = len > 0 ? malloc(len) : NULL;
    nm_metallib_t lib = {0};
    bool ok = bytes && fread(bytes,1,len,f) == (size_t)len && direct(bytes,len,&lib);
    fclose(f);
    char err[256] = {0};
    const nm_metallib_fn_t *fn = ok ? nm_metallib_find(&lib,name) : NULL;
    ok = fn && (!hash || !memcmp(fn->hash,hash,sizeof(fn->hash))) && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,name,m,err,sizeof(err));
    if (!ok) fprintf(stderr,"%s: %s\n",name,err);
    nm_metallib_dispose(&lib);
    free(bytes);
    return ok;
}

static bool prepare(uint8_t *image, enum scene_kind kind, nm_air_module_t *vs, nm_air_module_t *fs) {
    nm_render_program p;
    if (vs->arg_count != 1 || vs->args[0].kind != NM_ARG_VERTEX_ID ||
        fs->color_count != 1 || fs->color_slot[0] ||
        !nm_compile_render_options(vs,fs,false,kind==EDGE,kind==GLASS,&p)) return false;
    unsigned n = kind == GLASS ? 2 : 0;
    printf("%s VS=%u FS=%u SIMD16=%u varyings=%u scratch=%u\n",fs->kernel_name,
           p.vs.base.base.program_size,p.fs.base.program_size,p.fs.dispatch_16,
           p.fs.num_varying_inputs,p.fs.base.total_scratch);
    bool ok = p.vs.uses_vertexid && !p.vs.uses_instanceid && p.vs.base.urb_read_length &&
        p.vs.base.base.program_size && p.vs.base.base.program_size <= FS_OFFSET - VS_OFFSET &&
        p.fs.base.program_size <= STATE - FS_OFFSET && p.fs.dispatch_16 &&
        p.fs.prog_offset_16 < p.fs.base.program_size && !(p.fs.prog_offset_16 % 64) &&
        p.sampled == (kind != EDGE) && !p.vs.base.base.total_scratch && !p.fs.base.total_scratch &&
        p.fs.num_varying_inputs == n;
    for (unsigned i=0; i<n; i++)
        ok = ok && p.vs.base.vue_map.varying_to_slot[VARYING_SLOT_VAR0+i] == (int)i+2 &&
             p.fs.urb_setup[VARYING_SLOT_VAR0+i] == (int)i && !p.fs.flat_inputs && p.fs.barycentric_interp_modes;
    if (ok) {
        memcpy(image+VS_OFFSET,p.vs_code,p.vs.base.base.program_size);
        memcpy(image+FS_OFFSET,p.fs_code,p.fs.base.program_size);
        size_t size = build_batch(image,&p,false,kind,NULL,NULL);
        ok = size && size <= VS_OFFSET;
    }
    nm_render_dispose(&p);
    return ok;
}

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }
