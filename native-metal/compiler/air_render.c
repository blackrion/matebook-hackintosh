// SPDX-License-Identifier: MIT
#include "air_render.h"
#include <string.h>
#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "intel/compiler/brw/brw_nir.h"
#include "intel/dev/intel_debug.h"
#include "intel/dev/intel_device_info.h"
#include "util/ralloc.h"

#include "air_ops.h"

typedef struct { nir_def *field[17]; } aggregate;

static nir_def *lower(nir_builder *b, const nm_air_module_t *m, nir_def **v,
                      const nm_air_module_t *vertex, nm_render_program *program, nir_variable *output) {
    if (m->kernel_param_count != m->arg_count) return NULL;
    bool vs = m->stage == NM_AIR_STAGE_VERTEX;
    aggregate *agg = rzalloc_array(program->ctx, aggregate, m->value_count);
    if (!agg) return NULL;
    unsigned linked = 0, varying = 0, next_sampler = 0;
    bool standalone = !vertex;
    unsigned *textures = rzalloc_array(program->ctx, unsigned, m->value_count);
    unsigned *samplers = rzalloc_array(program->ctx, unsigned, m->value_count);
    if (!textures || !samplers) return NULL;
    for (unsigned i = 0; i < m->arg_count; i++) {
        const nm_air_arg_t *arg = &m->args[i];
        unsigned id = m->first_param_val_id + i;
        if (arg->param_index != i || arg->type_id >= m->type_count) return NULL;
        const nm_bc_type_t *t = &m->types[arg->type_id];
        snprintf(program->error, sizeof(program->error), "argument %u kind=%u", i, arg->kind);
        if (standalone && !vs && arg->kind == NM_ARG_TARGET && t->kind == NM_TY_VECTOR && t->bits == 4) {
            output->data.fb_fetch_output = true;
            v[id] = nir_load_var(b, output);
        } else if (arg->kind == NM_ARG_BUFFER && !arg->writable && t->kind == NM_TY_PTR &&
            (t->addr_space == 1 || t->addr_space == 2) && arg->buffer_index < (standalone ? 31u : 2u)) {
            v[id] = nir_imm_int64(b, NM_BUFFER_VA(arg->buffer_index));
        } else if (standalone && ((vs && arg->kind == NM_ARG_ATTRIBUTE) ||
                                  (!vs && arg->kind == NM_ARG_VARYING))) {
            unsigned width = t->kind == NM_TY_VECTOR ? t->bits : 1;
            unsigned elem = t->kind == NM_TY_VECTOR ? t->elem_type : arg->type_id;
            if (elem >= m->type_count || m->types[elem].kind != NM_TY_FLOAT ||
                width < 1 || width > 4 || varying >= 16 || arg->buffer_index >= 16) return NULL;
            nir_variable *in = nir_variable_create(b->shader, nir_var_shader_in,
                glsl_vec_type(width), arg->semantic);
            in->data.location = vs ? VERT_ATTRIB_GENERIC0 + arg->buffer_index : VARYING_SLOT_VAR0 + varying++;
            if (!vs) in->data.interpolation = INTERP_MODE_SMOOTH;
            v[id] = nir_load_var(b, in);
        } else if (vs && arg->kind == NM_ARG_VERTEX_ID)
            v[id] = nir_load_vertex_id_zero_base(b);
        else if (!vs && arg->kind == NM_ARG_POSITION)
            v[id] = nir_load_frag_coord(b);
        else if (!vs && arg->kind == NM_ARG_VARYING) {
            unsigned slot = 0;
            while (slot < vertex->varying_count && strcmp(vertex->outputs[slot], arg->semantic))
                slot++;
            if (slot == vertex->varying_count || t->kind != NM_TY_VECTOR ||
                (t->bits != 2 && t->bits != 4) || t->elem_type >= m->type_count ||
                m->types[t->elem_type].kind != NM_TY_FLOAT) return NULL;
            const nm_bc_type_t *fn = &vertex->types[vertex->kernel_fn_type_id];
            if (fn->elem_type >= vertex->type_count) return NULL;
            const nm_bc_type_t *ret = &vertex->types[fn->elem_type];
            if (ret->kind != NM_TY_STRUCT || slot + 1 >= ret->param_count ||
                (linked & (1u << slot))) return NULL;
            unsigned field = vertex->func_params[ret->param_start + slot + 1];
            if (field >= vertex->type_count || vertex->types[field].kind != NM_TY_VECTOR ||
                vertex->types[field].bits != t->bits ||
                vertex->types[field].elem_type >= vertex->type_count ||
                vertex->types[vertex->types[field].elem_type].kind != NM_TY_FLOAT) return NULL;
            linked |= 1u << slot;
            nir_variable *in = nir_variable_create(b->shader, nir_var_shader_in,
                                                    glsl_vec_type(t->bits), arg->semantic);
            in->data.location = VARYING_SLOT_VAR0 + slot;
            in->data.interpolation = INTERP_MODE_SMOOTH;
            v[id] = nir_load_var(b, in);
        } else if (!vs && (standalone || !arg->buffer_index) && t->kind == NM_TY_PTR && !arg->writable) {
            if (arg->kind == NM_ARG_TEXTURE && t->addr_space == 1) textures[id] = 1 + arg->buffer_index;
            else if (arg->kind == NM_ARG_SAMPLER && t->addr_space == 2 && arg->buffer_index < 16) {
                samplers[id] = 1 + arg->buffer_index;
                if (samplers[id] > next_sampler) next_sampler = samplers[id];
            }
            else return NULL;
        } else return NULL;
    }
    for (unsigned i = 0; i < m->value_count; i++) {
        const nm_bc_value_t *value = &m->values[i];
        // Standalone compilation reserves sampler slots for module globals.
        // The sampler descriptor is external state, never baked into the ISA.
        if (standalone && value->cast_source) {
            unsigned global = value->cast_source - 1;
            unsigned init = m->values[global].initializer;
            if (init && init <= m->value_count && m->values[init-1].is_const && next_sampler < 16)
                samplers[i] = ++next_sampler;
        }
        if (!value->is_const) continue;
        if (value->type_id >= m->type_count) return NULL;
        const nm_bc_type_t *t = &m->types[value->type_id];
        if (t->kind == NM_TY_VECTOR && t->bits <= 4 && t->elem_type < m->type_count) {
            nir_def *lanes[4];
            unsigned bits = m->types[t->elem_type].bits;
            for (unsigned j = 0; j < t->bits; j++)
                lanes[j] = nir_imm_intN_t(b, value->lanes[j], bits);
            v[i] = nir_vec(b, lanes, t->bits);
        } else if (t->kind == NM_TY_FLOAT || t->kind == NM_TY_HALF || t->kind == NM_TY_INT) {
            v[i] = nir_imm_intN_t(b, value->const_i64, t->bits);
        }
    }
    // If-convert forward SSA diamonds. Retain each incoming edge predicate
    // independently, including when two predecessors reach the same block.
    nir_def *active[128] = {nir_imm_true(b)}, *edges[128][2] = {0};
    unsigned targets[128][2] = {0}, block = 0;
    static const char *ops[] = {"?", "CAST", "GEP", "LOAD", "STORE", "BINOP", "RET",
        "INSERTELEMENT","EXTRACTELEMENT","SHUFFLEVECTOR","INSERTVAL","EXTRACTVAL",
        "CALL","CMP2","SELECT","BR","PHI","NEG"};
    for (unsigned i = 0; i < m->inst_count; i++) {
        const nm_bc_inst_t *op = &m->insts[i];
        if (op->op0 >= m->value_count || op->op1 >= m->value_count ||
            op->op2 >= m->value_count || op->dst_val >= m->value_count) return NULL;
        nir_def *a = v[op->op0], *r = v[op->op1], *res = NULL;
        snprintf(program->error, sizeof(program->error), "#%u %s subop=%u %s", i,
                 ops[op->kind], op->subop, op->kind == NM_OP_CALL ? m->values[op->subop].name : "");
        if (block >= 128 || !active[block] || op->dst_type >= m->type_count) return NULL;
        const nm_bc_type_t *dst = m->types + op->dst_type;
        unsigned width = dst->kind == NM_TY_VECTOR ? dst->bits : 1;
        if (dst->kind == NM_TY_VECTOR && dst->elem_type < m->type_count) dst = m->types + dst->elem_type;
        nir_def *z = v[op->op2];
        switch (op->kind) {
        case NM_OP_BR:
            if (op->count == 3 && (!a || a->bit_size != 1 || a->num_components != 1)) return NULL;
            for (unsigned j = 0; j < (op->count == 3 ? 2u : 1u); j++) {
                unsigned to = j ? op->flags : op->subop;
                if (to <= block || to >= 128) return NULL;
                nir_def *edge = active[block];
                if (op->count == 3) edge = nir_iand(b, edge, j ? nir_inot(b,a) : a);
                targets[block][j] = to;
                edges[block][j] = edge;
                active[to] = active[to] ? nir_ior(b,active[to],edge) : edge;
            }
            block++;
            continue;
        case NM_OP_PHI:
            for (unsigned j = 0; j < op->count; j += 2) {
                unsigned from = op->ids[j+1], id = op->ids[j];
                if (from >= block || id >= m->value_count || !v[id]) return NULL;
                nir_def *edge = edges[from][targets[from][0] == block ? 0 : 1];
                if (!edge || (targets[from][0] != block && targets[from][1] != block)) return NULL;
                res = res ? nir_bcsel(b,edge,v[id],res) : v[id];
            }
            break;
        case NM_OP_CMP: res = compare(b,op->subop,a,r); break;
        case NM_OP_SELECT:
            if (!a || !r || !z || z->bit_size != 1) return NULL;
            res = nir_bcsel(b,z,a,r);
            break;
        case NM_OP_NEG: if (a && !op->subop) res = nir_fneg(b,a); break;
        case NM_OP_GEP: res = gep(b,m,op,v); break;
        case NM_OP_LOAD: {
            // The host materializes post-initialization function constants.
            // A byte per global SSA ID keeps all alternatives live in the ISA.
            const nm_bc_value_t *ptr = &m->values[op->op0];
            if (!a && standalone && ptr->initializer && op->op0 < 4096 &&
                !strncmp(ptr->name,"_ZL",3) && dst->kind == NM_TY_INT && dst->bits == 8)
                a = nir_imm_int64(b,NM_BUFFER_VA(31) + op->op0);
            if (!a) snprintf(program->error, sizeof(program->error),
                "#%u LOAD unresolved pointer %%%u (global initializer=%u, bits=%u)",
                i, op->op0, m->values[op->op0].initializer, dst->bits);
            if (!a || a->bit_size != 64 || !width || width > 4 ||
                (dst->bits != 8 && dst->bits != 16 && dst->bits != 32 && dst->bits != 64)) return NULL;
            // Do not speculate memory operations on untaken paths.
            if (block) nir_push_if(b,active[block]);
            res = nir_load_global(b,width,dst->bits,a,.align_mul=dst->bits/8);
            if (block) {
                nir_push_else(b,NULL);
                nir_def *undef = nir_undef(b,width,dst->bits);
                nir_pop_if(b,NULL);
                res = nir_if_phi(b,res,undef);
            }
            break;
        }
        case NM_OP_CAST:
            if (!a) return NULL;
            switch (op->subop) {
            case 0: case 1: res = nir_u2uN(b,a,dst->bits); break;
            case 2: res = nir_i2iN(b,a,dst->bits); break;
            case 7: case 8: res = nir_f2fN(b,a,dst->bits); break;
            case 11: if (a->bit_size == dst->bits && width == a->num_components) res = a; break;
            default: return NULL;
            }
            break;
        case NM_OP_BINOP:
            if (!a || !r) return NULL;
            switch (op->subop) {
            case 0: case 1: case 2: case 4: {
                if (op->dst_type >= m->type_count || a->num_components != r->num_components)
                    return NULL;
                const nm_bc_type_t *t = &m->types[op->dst_type];
                if (t->kind == NM_TY_VECTOR && t->elem_type < m->type_count)
                    t = &m->types[t->elem_type];
                if (t->kind == NM_TY_FLOAT || t->kind == NM_TY_HALF)
                    res = op->subop == 0 ? nir_fadd(b,a,r) : op->subop == 1 ? nir_fsub(b,a,r) :
                          op->subop == 2 ? nir_fmul(b,a,r) : nir_fdiv(b,a,r);
                else if (t->kind == NM_TY_INT && op->subop <= 2)
                    res = op->subop == 0 ? nir_iadd(b,a,r) : op->subop == 1 ? nir_isub(b,a,r) : nir_imul(b,a,r);
                break;
            }
            case 7: res = nir_ishl(b, a, r); break;
            case 8: res = nir_ushr(b,a,r); break;
            case 11: res = nir_ior(b,a,r); break;
            case 10: res = nir_iand(b, a, r); break;
            case 12: res = nir_ixor(b, a, r); break;
            default: return NULL;
            }
            break;
        case NM_OP_INSERT_ELEMENT:
        case NM_OP_EXTRACT_ELEMENT: {
            bool insert = op->kind == NM_OP_INSERT_ELEMENT;
            const nm_bc_value_t *idx = &m->values[insert ? op->op2 : op->op1];
            if (!a || !idx->is_const || (uint64_t)idx->const_i64 >= a->num_components)
                return NULL;
            if (insert && (!r || r->num_components != 1)) return NULL;
            res = insert ? nir_vector_insert_imm(b, a, r, idx->const_i64)
                         : nir_channel(b, a, idx->const_i64);
            break;
        }
        case NM_OP_SHUFFLE: {
            const nm_bc_value_t *mask = &m->values[op->op2];
            if (!mask->is_const || !a || !r || width > 4 || r->num_components != a->num_components)
                return NULL;
            nir_def *lanes[4];
            for (unsigned j = 0; j < width; j++) {
                unsigned k = mask->lanes[j];
                unsigned len = a->num_components;
                if (k >= 2*len) return NULL;
                lanes[j] = nir_channel(b, k < len ? a : r, k % len);
            }
            res = nir_vec(b, lanes, width);
            break;
        }
        case NM_OP_INSERT_VALUE:
            if (!r || op->subop >= 17) return NULL;
            agg[op->dst_val] = agg[op->op0];
            agg[op->dst_val].field[op->subop] = r;
            continue;
        case NM_OP_CALL: {
            const char *name = m->values[op->subop].name;
            bool one = standalone && !strcmp(name,"air.sample_texture_1d.v4f32");
            if (!one && strcmp(name,"air.sample_texture_2d.v4f32") && strcmp(name,"air.sample_texture_2d.v4f16")) {
                res = math_call(b,name,op->count,a,r,z);
                break;
            }
            if (vs || op->count != 9 || !textures[op->op0] || !z || z->num_components != (one ? 1 : 2) ||
                !samplers[op->op1]) return NULL;
            const nm_bc_type_t *fn = m->types + m->values[op->subop].type_id;
            for (unsigned j = 0; j < 9; j++) {
                if (m->values[op->ids[j]].type_id != m->func_params[fn->param_start+j]) return NULL;
                if (j < 3) continue;
                const nm_bc_value_t *c = m->values + op->ids[j];
                if (!c->is_const || c->const_i64 != (j == 3 && !one ? -1 : 0) || c->lanes[0] || c->lanes[1])
                    return NULL;
            }
            nir_def *sample = nir_build_tex(b, one ? nir_texop_txl : nir_texop_tex, .coord = z,
                .lod = one ? nir_imm_float(b,0) : NULL,
                .texture_index = textures[op->op0], .sampler_index = samplers[op->op1]-1,
                .dim = one ? GLSL_SAMPLER_DIM_1D : GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_float32);
            agg[op->dst_val].field[0] = strstr(name,"f16") ? nir_f2f16(b,sample) : sample;
            program->sampled = true;
            continue;
        }
        case NM_OP_EXTRACT_VALUE:
            if (op->subop >= 17) return NULL;
            res = agg[op->op0].field[op->subop];
            break;
        case NM_OP_RET:
            if (vs) {
                a = agg[op->op0].field[0];
                for (unsigned j = 0; j < m->varying_count; j++) {
                    nir_def *field = agg[op->op0].field[j+1];
                    if (!field || field->num_components > 4)
                        return NULL;
                    nir_variable *out = nir_variable_create(b->shader, nir_var_shader_out,
                        glsl_vec_type(field->num_components), m->outputs[j]);
                    out->data.location = VARYING_SLOT_VAR0 + j;
                    nir_store_var(b, out, field, (1u << field->num_components) - 1);
                }
            }
            if (!vs && m->color_count > 1) {
                if (!standalone || m->color_count > 8) return NULL;
                a = agg[op->op0].field[0];
                for (unsigned j = 1; j < m->color_count; j++) {
                    nir_def *field = agg[op->op0].field[j];
                    if (!field || field->bit_size != 32 || field->num_components > 4) return NULL;
                    nir_variable *rt = nir_variable_create(b->shader, nir_var_shader_out,
                        glsl_vec_type(field->num_components), "color");
                    rt->data.location = FRAG_RESULT_DATA0 + j;
                    nir_store_var(b,rt,field,(1u << field->num_components)-1);
                }
            }
            if (!vs && standalone && a && a->num_components < 4)
                a = nir_pad_vector(b,a,4);
            if (a && a->bit_size == 16) a = nir_f2f32(b,a);
            return i + 1 == m->inst_count && a && a->num_components == 4 ? a : NULL;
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
                                      const nm_air_module_t *m, nm_render_program *p,
                                      const nm_air_module_t *vertex) {
    bool vs = m->stage == NM_AIR_STAGE_VERTEX;
    mesa_shader_stage stage = vs ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
    nir_builder b = nir_builder_init_simple_shader(stage, &compiler->nir_options[stage],
                                                    "%s", m->kernel_name);
    ralloc_steal(p->ctx, b.shader);
    nir_def **values = rzalloc_array(p->ctx, nir_def *, m->value_count);
    nir_variable *out = nir_variable_create(b.shader, nir_var_shader_out,
                                             glsl_vec4_type(), vs ? "position" : "color");
    out->data.location = vs ? VARYING_SLOT_POS : FRAG_RESULT_DATA0;
    nir_def *result = values ? lower(&b, m, values, vertex, p, out) : NULL;
    if (!result) return NULL;
    nir_store_var(&b, out, result, 0xf);
    // Metal position.xy is sampled at pixel centers. BRW lowers to integer pixel coordinates.
    if (!vs) nir_lower_wpos_center(b.shader);
    nir_validate_shader(b.shader, "AIR graphics");
    p->validated = true;
    snprintf(p->error, sizeof(p->error), "brw_compile");
    struct brw_nir_compiler_opts opts = {0};
    brw_preprocess_nir(compiler, b.shader, &opts);
    nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
    struct brw_vs_prog_key vk = {.max_payload_percent = 90};
    struct brw_fs_prog_key fk = {.nr_color_regions = m->color_count};
    struct brw_compile_params params = {
        .mem_ctx = p->ctx, .nir = b.shader,
        .key = vs ? &vk.base : &fk.base,
        .prog_data = vs ? &p->vs.base.base : &p->fs.base,
    };
    if (!vs) {
        if (!vertex) brw_compute_vue_map(p->dev, &p->vs.base.vue_map,
            b.shader->info.inputs_read | VARYING_BIT_POS, INTEL_VUE_LAYOUT_FIXED, 1);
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
    dev->mem_alignment = 4096; // private VM bind granularity, absent from offline PCI info
    struct brw_compiler *compiler = brw_compiler_create(p->ctx, dev);
    if (!compiler) goto fail;
    compiler->shader_debug_log = compiler->shader_perf_log = quiet;
    p->dev = dev;
    p->vs_code = compile_stage(compiler, vs, p, vs);
    if (!p->vs_code) goto fail;
    p->fs_code = compile_stage(compiler, fs, p, vs);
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


unsigned nm_compile_stage(const nm_air_module_t *m, bool *validated, char *error, size_t cap) {
    process_intel_debug_variable();
    glsl_type_singleton_init_or_ref();
    nm_render_program p = {.ctx = ralloc_context(NULL)};
    struct intel_device_info dev;
    unsigned bytes = 0;
    if (intel_get_device_info_for_build(0x7d55, &dev)) {
        dev.mem_alignment = 4096;
        p.dev = &dev;
        struct brw_compiler *compiler = brw_compiler_create(p.ctx, &dev);
        if (compiler) {
            compiler->shader_debug_log = compiler->shader_perf_log = quiet;
            if (compile_stage(compiler,m,&p,NULL))
                bytes = m->stage == NM_AIR_STAGE_VERTEX ? p.vs.base.base.program_size : p.fs.base.program_size;
        }
    }
    *validated = p.validated;
    snprintf(error,cap,"%s",bytes ? "" : p.error);
    nm_render_dispose(&p);
    return bytes;
}
