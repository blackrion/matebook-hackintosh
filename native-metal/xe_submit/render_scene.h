// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/air_render.h"
#include "render_batch.h"
#include "../air/direct.h"


#include <IOSurface/IOSurfaceRef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool compile_library(const char *path, bool textured, bool layers, enum scene_kind kind, nm_render_program *p, nm_render_program *upper) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return false; }
    if (fseek(fp,0,SEEK_END)) { fclose(fp); return false; }
    long len = ftell(fp);
    rewind(fp);
    uint8_t *data = len > 0 ? malloc(len) : NULL;
    size_t size = data ? fread(data,1,len,fp) : 0;
    fclose(fp);
    char err[256] = {0};
    nm_metallib_t lib = {0};
    nm_air_module_t m[2] = {0};
    bool ok = size && size == (size_t)len && direct(data, size, &lib);
    for (unsigned i = 0; ok && i < 2; i++) {
        const nm_metallib_fn_t *f = nm_metallib_find(&lib, kind >= QC_FLOAT ?
            (i ? (kind == QC_UINT ? "read_surf_frag_rg_uint" : "read_surf_frag") : "read_surf_vert") :
            kind == STENCIL ? (i ? "mask_fs" : "mask_vs") :
            two_inputs(kind) ? (i ? "yuv_fs" : "yuv_vs") :
            kind == HDR_MIP ? (i ? "hdr_fs" : "hdr_vs") :
            kind == QC_EDR ? (i ? "edr_scale_lph" : "std_vert1_lph") :
            kind == QC_AXIAL ? (i ? "axial_shading_frag_lph" : "std_vert1_lph") :
            kind == VBUF ? (i ? "vbuf_fs" : "vbuf_vs") :
            kind == QC_FX ? (i ? "single_pass_blur_3_lph" : "downsample_blur_vert_lph") :
            kind == PRIMITIVES ? (i ? "primitives_fs" : "primitives_vs") :
            kind == BLUR ? (i ? "ShadowHorizontalBlurFragment" : "SimpleVertexShadow") :
            kind == SKYLIGHT ?
            (textured ? (i ? "SimpleTextureFragment" : "SimpleVertex") :
                        (i ? "SimpleColorFragment" : "SimpleColorVertex")) : layers ?
            (i ? "composite_fs" : "composite_vs") : textured ?
            (i ? "tex_fs" : "tex_vs") : (i ? "tri_fs" : "tri_vs"));
        ok = f && f->stage == i && nm_air_bc_decode(f->bitcode, f->bitcode_size,
                    f->name, &m[i], err, sizeof(err)) && m[i].stage == i;
        if (ok) printf("AIR %s: %u instructions, %u helpers\n", f->name, m[i].inst_count, m[i].helper_count);
    }
    bool std_vert = kind == QC_AXIAL || kind == QC_EDR;
    if (ok && std_vert) {
        const nm_air_arg_t *v = m[0].args, *f = m[1].args;
        ok = m[0].arg_count == 5 && m[0].varying_count == 2 &&
             v[0].kind == NM_ARG_ATTRIBUTE && !v[0].buffer_index &&
             v[1].kind == NM_ARG_ATTRIBUTE && v[1].buffer_index == 1 &&
             v[2].kind == NM_ARG_ATTRIBUTE && v[2].buffer_index == 3 &&
             v[3].kind == NM_ARG_BUFFER && v[3].buffer_index == 2 &&
             v[4].kind == NM_ARG_BUFFER && v[4].buffer_index == 3;
        if (kind == QC_EDR) {
            ok = ok && m[1].arg_count == 8 && f[0].kind == NM_ARG_POSITION &&
                 f[1].kind == NM_ARG_VARYING && !strcmp(m[0].outputs[0],f[1].semantic) &&
                 f[2].kind == NM_ARG_VARYING && !strcmp(m[0].outputs[1],f[2].semantic) &&
                 f[3].kind == NM_ARG_BUFFER && f[3].buffer_index == 7 &&
                 f[4].kind == NM_ARG_BUFFER && f[4].buffer_index == 5 &&
                 f[5].kind == NM_ARG_TEXTURE && f[5].buffer_index == 9 &&
                 f[6].kind == NM_ARG_TARGET && !f[6].buffer_index &&
                 f[7].kind == NM_ARG_BUFFER && f[7].buffer_index == 1 &&
                 m[1].color_count == 1 && !m[1].color_slot[0];
            if (ok) m[1].args[5].buffer_index = 0;
        } else {
            ok = ok && m[1].arg_count == 6 && f[0].kind == NM_ARG_POSITION &&
                 f[1].kind == NM_ARG_VARYING && !strcmp(m[0].outputs[0],f[1].semantic) &&
                 f[2].kind == NM_ARG_VARYING && !strcmp(m[0].outputs[1],f[2].semantic) &&
                 f[3].kind == NM_ARG_TEXTURE && f[3].buffer_index == 3 &&
                 f[4].kind == NM_ARG_SAMPLER && !f[4].buffer_index &&
                 f[5].kind == NM_ARG_BUFFER && f[5].buffer_index == 1 &&
                 m[1].color_count == 2 && !m[1].color_slot[0] && m[1].color_slot[1] == 1;
            if (ok) {
                // Bind only attachment 0. Both framework AIR functions remain immutable.
                m[1].color_count = 1;
                m[1].args[3].buffer_index = 0;
            }
        }
    }
    if (ok && m[1].color_count != (kind == PRIMITIVES ? 2u : 1u)) ok = false;
    uint8_t constants[256] = {0};
    bool fetch = kind == VBUF || kind == QC_FX || kind == QC_AXIAL || kind == QC_EDR;
    if (ok && fetch && !std_vert) {
        const nm_air_arg_t *v = m[0].args, *f = m[1].args;
        bool fx = kind == QC_FX;
        ok = m[0].arg_count == (fx ? 5u : 2u) && m[0].varying_count == 1 &&
             v[0].kind == NM_ARG_ATTRIBUTE && !v[0].buffer_index &&
             v[1].kind == NM_ARG_ATTRIBUTE && v[1].buffer_index == 1 &&
             v[0].type_id < m[0].type_count && v[1].type_id < m[0].type_count &&
             m[0].types[v[0].type_id].kind == NM_TY_VECTOR &&
             m[0].types[v[1].type_id].kind == NM_TY_VECTOR &&
             m[0].types[v[0].type_id].bits == (fx ? 4u : 2u) &&
             m[0].types[v[1].type_id].bits == (fx ? 2u : 4u);
        if (ok && fx) {
            ok = v[2].kind == NM_ARG_ATTRIBUTE && v[2].buffer_index == 3 &&
                 v[3].kind == NM_ARG_BUFFER && v[3].buffer_index == 2 &&
                 v[4].kind == NM_ARG_BUFFER && v[4].buffer_index == 3 &&
                 m[1].arg_count == 6 && f[0].kind == NM_ARG_POSITION &&
                 f[1].kind == NM_ARG_VARYING && !strcmp(m[0].outputs[0],f[1].semantic) &&
                 f[2].kind == NM_ARG_TEXTURE && f[2].buffer_index == 3 &&
                 f[3].kind == NM_ARG_SAMPLER && !f[3].buffer_index &&
                 f[4].kind == NM_ARG_BUFFER && f[4].buffer_index == 1 &&
                 f[5].kind == NM_ARG_BUFFER && f[5].buffer_index == 6;
            // Map Metal texture 3 to our sole sampled BTI.
            // Keep the framework AIR immutable.
            unsigned taps = 0;
            for (unsigned j=0; ok && j<m[1].inst_count; j++) {
                const nm_bc_inst_t *op = m[1].insts+j;
                if (op->kind == NM_OP_CALL && op->subop < m[1].value_count &&
                    !strcmp(m[1].values[op->subop].name,"air.sample_texture_2d.v4f16")) taps++;
            }
            ok = ok && taps == 4;
            if (ok) m[1].args[2].buffer_index = 0;
        }
    } else if (ok && kind == BLUR) {
        const nm_air_arg_t *v = m[0].args, *f = m[1].args;
        ok = m[0].arg_count == 3 && m[0].varying_count == 1 &&
             v[0].kind == NM_ARG_ATTRIBUTE && !v[0].buffer_index &&
             v[1].kind == NM_ARG_ATTRIBUTE && v[1].buffer_index == 1 &&
             v[2].kind == NM_ARG_BUFFER && v[2].buffer_index == 1 &&
             m[1].arg_count == 6 && f[0].kind == NM_ARG_POSITION && f[1].kind == NM_ARG_VARYING &&
             !strcmp(m[0].outputs[0],f[1].semantic) && f[2].kind == NM_ARG_TEXTURE && !f[2].buffer_index &&
             f[3].kind == NM_ARG_BUFFER && f[3].buffer_index == 2 &&
             f[4].kind == NM_ARG_BUFFER && f[4].buffer_index == 3 &&
             f[5].kind == NM_ARG_BUFFER && f[5].buffer_index == 1 &&
             m[1].first_param_val_id <= sizeof(constants) && m[1].color_count == 1;
        bool radius = false, horizontal = false;
        for (unsigned j = 0; ok && j < m[1].first_param_val_id; j++) {
            const char *name = m[1].values[j].name;
            if (!strcmp(name,"_ZL13is_horizontal")) { horizontal = true; constants[j] = 2; }
            if (strncmp(name,"_ZL",3) || (!strstr(name,"is_radius_") && !strstr(name,"is_rim_"))) continue;
            bool selected = !strcmp(name,"_ZL15is_radius_eq_12");
            constants[j] = 1 + selected;
            radius |= selected;
        }
        unsigned samples = 0;
        for (unsigned j = 0; ok && j < m[1].helper_count; j++) {
            const nm_air_module_t *h = m[1].helpers + j;
            if (!strstr(m[1].values[h->kernel_fn_val_id].name,"apply_gaussian_blur_horizontal_radius_12N"))
                continue;
            for (unsigned k = 0; k < h->inst_count; k++)
                if (h->insts[k].kind == NM_OP_CALL &&
                    !strcmp(h->values[h->insts[k].subop].name,"air.sample_texture_2d.v4f32")) samples++;
        }
        ok = ok && radius && horizontal && samples == 13;
        if (ok) puts("SkyLight horizontal radius 12, 13 linear samples, rim disabled");
        m[1].bool_constants = constants;
    } else if (ok && kind == PRIMITIVES) {
        ok = m[0].arg_count == 2 && m[0].args[0].kind == NM_ARG_VERTEX_ID &&
             m[0].args[1].kind == NM_ARG_INSTANCE_ID && m[0].varying_count == 1 &&
             m[1].color_count == 2 && !m[1].color_slot[0] && m[1].color_slot[1] == 1;
    } else if (ok && kind >= QC_FLOAT) {
        const nm_air_arg_t *f = m[1].args;
        ok = m[0].arg_count == 1 && m[0].args[0].kind == NM_ARG_VERTEX_ID &&
             !m[0].varying_count && m[1].color_count == 1 && !m[1].color_slot[0] &&
             m[1].arg_count == 3 && f[0].kind == NM_ARG_POSITION &&
             f[1].kind == NM_ARG_BUFFER && !f[1].buffer_index && !f[1].writable &&
             f[2].kind == NM_ARG_TEXTURE && !f[2].buffer_index && !f[2].writable;
        if (ok) puts("VUE position only, buffer 0 mip=0, texture 0, built-in read sampler, RT 0");
    } else if (ok && kind == SKYLIGHT) {
        const nm_air_arg_t *v = m[0].args, *f = m[1].args;
        ok = m[0].arg_count == 3 && m[0].varying_count == 1 &&
             v[0].kind == NM_ARG_ATTRIBUTE && !v[0].buffer_index &&
             v[1].kind == NM_ARG_ATTRIBUTE && v[1].buffer_index == 1 &&
             v[2].kind == NM_ARG_BUFFER && v[2].buffer_index == 1 &&
             m[1].arg_count == (textured ? 4u : 2u) && f[0].kind == NM_ARG_POSITION &&
             f[1].kind == NM_ARG_VARYING && !strcmp(m[0].outputs[0],f[1].semantic) &&
             (!textured || (f[2].kind == NM_ARG_TEXTURE && !f[2].buffer_index &&
                            f[3].kind == NM_ARG_SAMPLER && !f[3].buffer_index));
        if (ok) printf("attributes 0/1 matrix buffer 1 varying %s%s\n",f[1].semantic,
                       textured ? " texture 0 sampler 0" : "");
    } else if (ok && layers && !std_vert) {
        unsigned mask = 0;
        for (unsigned stage = 0; stage < 2; stage++) {
            bool bound = false;
            for (unsigned j = 0; j < m[stage].arg_count; j++) {
                const nm_air_arg_t *arg = &m[stage].args[j];
                if (arg->kind != NM_ARG_BUFFER) continue;
                if (arg->buffer_index != stage || bound) ok = false;
                bound = true;
            }
            if (!bound) ok = false;
            for (unsigned j = 0; j < m[stage].inst_count; j++)
                mask |= 1u << m[stage].insts[j].kind;
        }
        unsigned required = (1u << NM_OP_GEP) | (1u << NM_OP_LOAD) | (1u << NM_OP_CMP) |
                            (1u << NM_OP_SELECT) | (1u << NM_OP_BR) | (1u << NM_OP_PHI);
        if ((mask & required) != required) ok = false;
        if (!ok) snprintf(err,sizeof(err),"unexpected layer bindings or AIR control flow");
    }
    if (ok) ok = nm_compile_render_options(&m[0], &m[1], fetch, false, two_inputs(kind), p);
    if (ok && upper) {
        // Specialize only the decoded resource slots. The AIR bytes stay immutable.
        for (unsigned stage=0; stage<2; stage++)
            for (unsigned j=0; j<m[stage].arg_count; j++)
                if (m[stage].args[j].kind == NM_ARG_BUFFER) m[stage].args[j].buffer_index += 2;
        ok = nm_compile_render(&m[0], &m[1], upper);
        if (!ok) nm_render_dispose(p);
    }
    if (!ok) fprintf(stderr, "Graphics compilation failed: %s\n", err);
    for (unsigned i = 0; i < 2; i++) nm_air_module_dispose(&m[i]);
    nm_metallib_dispose(&lib);
    free(data);
    return ok;
}

// Empirical 7D55 RGBA8 nearest sample -> R10G10B10A2 blend input.
// Transition points measured at full alpha, checked at 1/3 and 2/3.
static inline unsigned quantize(unsigned c, unsigned max) {
    return max == 1023 ? 4*c + (c >= 43) + (c >= 130) + (c >= 214)
                       : (c*max + 127) / 255;
}

#include "surface_submit.h"

static int run_render_scene(const char *path, bool textured, bool offline, const scene *test, enum scene_kind kind) {
    nm_render_program p, second = {0};
    nm_render_program *upper = test->draws == 2 && kind != STENCIL && kind != PRIMITIVES ? &second : NULL;
    if ((kind == STENCIL) != (test->verify_stencil != NULL) ||
        (kind == QC_EDR) != (test->init_target != NULL)) return 1;
    if ((kind == PRIMITIVES) != (test->verify_mrt != NULL)) return 1;
    if (!test->draws || test->draws > 2 || (upper && (!test->uniforms || RT == UPPER_TEX))) return 1;
    if (!compile_library(path, textured, test->uniforms != NULL, kind, &p, upper)) return 1;
    printf("VS %uB vertex_id=%d urb_read=%u grf_start=%u urb=%ux%u@%u threads=%u\n",
           p.vs.base.base.program_size, p.vs.uses_vertexid, p.vs.base.urb_read_length,
           p.vs.base.base.dispatch_grf_start_reg, p.urb.entries[0], p.urb.size[0],
           p.urb.start[0], p.vs_threads);
    printf("FS %uB SIMD8/16/32=%d/%d/%d offsets=0/%u/%u grf_start=%u/%u/%u flat=%x bary=%x kill=%d\n",
           p.fs.base.program_size, p.fs.dispatch_8, p.fs.dispatch_16, p.fs.dispatch_32,
           p.fs.prog_offset_16, p.fs.prog_offset_32, p.fs.base.dispatch_grf_start_reg,
           p.fs.dispatch_grf_start_reg_16, p.fs.dispatch_grf_start_reg_32,
           p.fs.flat_inputs, p.fs.barycentric_interp_modes, p.fs.uses_kill);
    printf("FS source depth=%d w=%d varying_inputs=%u\n",
           p.fs.uses_src_depth, p.fs.uses_src_w, p.fs.num_varying_inputs);
    int status = 1;
    uint8_t *image = calloc(1, BYTES);
    bool fetch = kind == VBUF || kind == QC_FX || kind == QC_AXIAL || kind == QC_EDR;
    bool std_vert = kind == QC_AXIAL || kind == QC_EDR;
    if (fetch && (p.vs.inputs_read != ((std_vert ? UINT64_C(11) : UINT64_C(3)) << VERT_ATTRIB_GENERIC0) ||
                  p.vs.base.urb_read_length != (std_vert ? 2u : 1u))) {
        fprintf(stderr,"Unexpected VF mask %llx\n",(unsigned long long)p.vs.inputs_read);
        goto done;
    }
    if (!image || p.vs.uses_instanceid != (kind == PRIMITIVES) || p.vs.uses_vertexid == fetch || !p.vs.base.urb_read_length ||
        !p.vs.base.base.program_size || p.vs.base.base.program_size > 4096 ||
        p.fs.base.program_size > STATE - FS_OFFSET || !p.fs.dispatch_16 ||
        p.fs.prog_offset_16 >= p.fs.base.program_size || p.fs.prog_offset_16 % 64 ||
        p.sampled != textured || p.fs.num_varying_inputs != (kind >= QC_EDR ? 0u : kind == QC_AXIAL ? 2u : kind == STENCIL ? 0u : kind != LOCAL ? 1u : textured ? 2u : 0u) ||
        p.vs.base.base.total_scratch || p.fs.base.total_scratch) {
        fprintf(stderr, "Unsupported shader payload\n");
        goto done;
    }
    memcpy(image + VS_OFFSET, p.vs_code, p.vs.base.base.program_size);
    memcpy(image + FS_OFFSET, p.fs_code, p.fs.base.program_size);
    if (p.fs.num_varying_inputs) {
        // SBE reads one pair of vec4s after the header/position. Without
        // swizzling, VUE order must exactly match the FS attribute indices.
        for (int i = 0; i < (int)p.fs.num_varying_inputs; i++) {
            int slot = p.vs.base.vue_map.varying_to_slot[VARYING_SLOT_VAR0 + i];
            int attr = p.fs.urb_setup[VARYING_SLOT_VAR0 + i];
            printf("varying %d VUE=%d FS=%d\n", i, slot, attr);
            if (slot != 2 + i || attr != i || p.fs.flat_inputs || !p.fs.barycentric_interp_modes)
                goto done;
        }
    }
    if (textured && kind != HDR_MIP && !test->input) {
        for (unsigned y = 0; y < TEX_SIDE; y++)
            for (unsigned x = 0; x < TEX_SIDE; x++)
                ((uint32_t *)(image + TEX))[y * TEX_SIDE + x] = test->texel(x, y);
    }
    if (upper) {
        // Both draws share the VUE, URB, sampler, and PS dispatch configuration.
        if (!second.sampled || !second.vs.base.base.program_size || second.vs.base.base.program_size > 4096 ||
            second.fs.base.program_size > 4096 || !second.fs.dispatch_16 ||
            second.fs.prog_offset_16 >= second.fs.base.program_size || second.fs.prog_offset_16 % 64 ||
            second.vs.base.base.total_scratch || second.fs.base.total_scratch ||
            second.vs.base.urb_read_length != p.vs.base.urb_read_length ||
            second.vs.base.base.dispatch_grf_start_reg != p.vs.base.base.dispatch_grf_start_reg ||
            second.fs.dispatch_grf_start_reg_16 != p.fs.dispatch_grf_start_reg_16 ||
            second.fs.num_varying_inputs != p.fs.num_varying_inputs ||
            second.fs.barycentric_interp_modes != p.fs.barycentric_interp_modes) goto done;
        memcpy(image+UPPER_VS,second.vs_code,second.vs.base.base.program_size);
        memcpy(image+UPPER_FS,second.fs_code,second.fs.base.program_size);
    }
    if (test->uniforms)
        for (unsigned i=0; i<test->draws; i++) test->uniforms(image,i);
    // The full-resolution benchmark exercises only the tiled target.
    for (unsigned target = RT_HEIGHT != SIDE; target < (textured && (kind == LOCAL || test->input) ? 2u : 1u); target++) {
        bool tiled = target == 1;
        if (!textured || (tiled && !test->uniforms && !test->input)) {
            for (unsigned i = RT; i < BYTES; i += 4)
                *(uint32_t *)(image + i) = textured ? test->background(tiled) : SENTINEL;
        }
        size_t bytes = build_batch(image, &p, tiled, kind, upper, test->fill_level);
        printf("gen125 batch=%zuB push=%uKiB PS threads=%u\n", bytes, p.push_kb, p.ps_threads);
        fflush(stdout);
        if (!bytes || bytes > VS_OFFSET) { status = 1; break; }
        status = offline ? !audit_passed(audit_loaded_images()) : submit(image, textured || fetch || kind == STENCIL || kind == SKYLIGHT || kind == PRIMITIVES, tiled, test, false);
        if (status) break;
    }
done:
    free(image);
    if (upper) nm_render_dispose(upper);
    nm_render_dispose(&p);
    return status;
}

static inline int run_scene(const char *path, bool textured, bool offline, const scene *test) {
    return run_render_scene(path, textured, offline, test, LOCAL);
}
