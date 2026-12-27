// SPDX-License-Identifier: MIT
#include "air_render.h"
#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "intel/compiler/brw/brw_nir.h"
#include "intel/dev/intel_debug.h"
#include "intel/dev/intel_device_info.h"
#include "util/ralloc.h"

static nir_def *lower(nir_builder *b, const nm_air_module_t *m, nir_def **v) {
    if (m->kernel_param_count != m->arg_count || m->arg_count > 1) return NULL;
    bool vs = m->stage == NM_AIR_STAGE_VERTEX;
    if (m->arg_count) {
        if (m->args[0].param_index || m->args[0].kind !=
            (vs ? NM_ARG_VERTEX_ID : NM_ARG_POSITION)) return NULL;
        v[m->first_param_val_id] = vs ? nir_load_vertex_id_zero_base(b) : nir_load_frag_coord(b);
    }
    for (unsigned i = 0; i < m->value_count; i++) {
        const nm_bc_value_t *value = &m->values[i];
        if (!value->is_const) continue;
        if (value->type_id >= m->type_count) return NULL;
        const nm_bc_type_t *t = &m->types[value->type_id];
        if (t->kind == NM_TY_VECTOR && t->bits == 4) {
            const uint32_t *p = value->lanes;
            v[i] = nir_imm_ivec4(b, p[0], p[1], p[2], p[3]);
        } else if (t->kind == NM_TY_FLOAT || t->kind == NM_TY_INT) {
            v[i] = nir_imm_int(b, (int)value->const_i64);
        }
    }
    for (unsigned i = 0; i < m->inst_count; i++) {
        const nm_bc_inst_t *op = &m->insts[i];
        if (op->op0 >= m->value_count || op->op1 >= m->value_count ||
            op->op2 >= m->value_count || op->dst_val >= m->value_count) return NULL;
        nir_def *a = v[op->op0], *r = v[op->op1], *res = NULL;
        if (!a && op->kind != NM_OP_INSERT_VALUE) return NULL;
        switch (op->kind) {
        case NM_OP_CAST:
            if (op->subop != 11) return NULL; // same-width bitcast
            res = a;
            break;
        case NM_OP_BINOP:
            if (!r) return NULL;
            switch (op->subop) {
            case 2:
                if (op->dst_type >= m->type_count ||
                    m->types[op->dst_type].kind != NM_TY_FLOAT) return NULL;
                res = nir_fmul(b, a, r);
                break;
            case 7: res = nir_ishl(b, a, r); break;
            case 10: res = nir_iand(b, a, r); break;
            case 12: res = nir_ixor(b, a, r); break;
            default: return NULL;
            }
            break;
        case NM_OP_INSERT_ELEMENT:
        case NM_OP_EXTRACT_ELEMENT: {
            bool insert = op->kind == NM_OP_INSERT_ELEMENT;
            const nm_bc_value_t *idx = &m->values[insert ? op->op2 : op->op1];
            if (!idx->is_const || (uint64_t)idx->const_i64 >= 4 || a->num_components != 4)
                return NULL;
            if (insert && (!r || r->num_components != 1)) return NULL;
            res = insert ? nir_vector_insert_imm(b, a, r, idx->const_i64)
                         : nir_channel(b, a, idx->const_i64);
            break;
        }
        case NM_OP_SHUFFLE: {
            const nm_bc_value_t *mask = &m->values[op->op2];
            if (!mask->is_const || !r || a->num_components != 4 || r->num_components != 4)
                return NULL;
            nir_def *lanes[4];
            for (unsigned j = 0; j < 4; j++) {
                unsigned k = mask->lanes[j];
                if (k >= 8) return NULL;
                lanes[j] = nir_channel(b, k < 4 ? a : r, k % 4);
            }
            res = nir_vec(b, lanes, 4);
            break;
        }
        case NM_OP_INSERT_VALUE: res = r; break; // sole position field
        case NM_OP_RET:
            return i + 1 == m->inst_count && a->num_components == 4 ? a : NULL;
        default: return NULL;
        }
        if (!res) return NULL;
        v[op->dst_val] = res;
    }
    return NULL;
}

static void quiet(void *data, unsigned *id, const char *fmt, ...) {
    (void)data; (void)id; (void)fmt;
}

static const unsigned *compile_stage(const struct brw_compiler *compiler,
                                      const nm_air_module_t *m, nm_render_program *p) {
    bool vs = m->stage == NM_AIR_STAGE_VERTEX;
    mesa_shader_stage stage = vs ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
    nir_builder b = nir_builder_init_simple_shader(stage, &compiler->nir_options[stage],
                                                    "%s", m->kernel_name);
    ralloc_steal(p->ctx, b.shader);
    nir_def **values = rzalloc_array(p->ctx, nir_def *, m->value_count);
    nir_def *result = values ? lower(&b, m, values) : NULL;
    if (!result) return NULL;
    nir_variable *out = nir_variable_create(b.shader, nir_var_shader_out,
                                             glsl_vec4_type(), vs ? "position" : "color");
    out->data.location = vs ? VARYING_SLOT_POS : FRAG_RESULT_DATA0;
    nir_store_var(&b, out, result, 0xf);
    // Metal position.xy is sampled at pixel centers. BRW lowers to integer pixel coordinates.
    if (!vs) nir_lower_wpos_center(b.shader);
    nir_validate_shader(b.shader, "AIR graphics");
    struct brw_nir_compiler_opts opts = {0};
    brw_preprocess_nir(compiler, b.shader, &opts);
    nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
    struct brw_vs_prog_key vk = {.max_payload_percent = 90};
    struct brw_fs_prog_key fk = {.nr_color_regions = 1};
    struct brw_compile_params params = {
        .mem_ctx = p->ctx, .nir = b.shader,
        .key = vs ? &vk.base : &fk.base,
        .prog_data = vs ? &p->vs.base.base : &p->fs.base,
    };
    if (!vs) {
        params.fs.vue_map = &p->vs.base.vue_map;
        params.fs.max_polygons = 1;
    }
    // Public dispatcher selects brw_compile_vs / brw_compile_fs by NIR stage.
    const unsigned *code = brw_compile(compiler, &params);
    if (!code) fprintf(stderr, "%s: %s\n", m->kernel_name, params.error_str ? params.error_str : "compile failed");
    return code;
}

bool nm_compile_render(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       nm_render_program *p) {
    *p = (nm_render_program){0};
    if (vs->stage != NM_AIR_STAGE_VERTEX || fs->stage != NM_AIR_STAGE_FRAGMENT) return false;
    process_intel_debug_variable();
    glsl_type_singleton_init_or_ref();
    p->ctx = ralloc_context(NULL);
    struct intel_device_info *dev = rzalloc(p->ctx, struct intel_device_info);
    if (!dev || !intel_get_device_info_for_build(0x7d55, dev)) goto fail;
    struct brw_compiler *compiler = brw_compiler_create(p->ctx, dev);
    if (!compiler) goto fail;
    compiler->shader_debug_log = compiler->shader_perf_log = quiet;
    p->vs_code = compile_stage(compiler, vs, p);
    if (!p->vs_code) goto fail;
    p->fs_code = compile_stage(compiler, fs, p);
    if (!p->fs_code) goto fail;
    p->vs_threads = dev->max_vs_threads;
    p->ps_threads = dev->max_threads_per_psd;
    p->push_kb = dev->max_constant_urb_size_kb;
    for (unsigned i = 0; i < 4; i++) p->urb.size[i] = 1;
    p->urb.size[MESA_SHADER_VERTEX] = p->vs.base.urb_entry_size;
    bool constrained;
    intel_get_urb_config(dev, intel_get_default_l3_config(dev), false, false,
                         &p->urb, &constrained);
    return true;
fail:
    nm_render_dispose(p);
    return false;
}

void nm_render_dispose(nm_render_program *p) {
    if (p->ctx) {
        ralloc_free(p->ctx);
        glsl_type_singleton_decref();
        *p = (nm_render_program){0};
    }
}
