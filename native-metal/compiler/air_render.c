// SPDX-License-Identifier: MIT
#include "air_render.h"
#include <string.h>
#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "intel/compiler/brw/brw_nir.h"
#include "intel/dev/intel_debug.h"
#include "intel/dev/intel_device_info.h"
#include "util/ralloc.h"
#include "dump.h"

#include "air_ops.h"
#include "air_matrix.h"
#include "func_const.h"

// BRW records the instruction offsets. A fresh arena only needs its two
// address words written into its own copy of the program at encode time.
static nir_def *table_address(nir_builder *b, const nm_air_module_t *m, unsigned offset) {
    if (!m->table_relocs) return nir_imm_int64(b,m->pointer_table+offset);
    nir_def *lo=nir_load_reloc_const_intel(b,NM_TABLE_LOW,0);
    nir_def *hi=nir_load_reloc_const_intel(b,NM_TABLE_HIGH,0);
    return nir_iadd_imm(b,nir_pack_64_2x32_split(b,lo,hi),offset);
}

static nir_def *grid_extent(nir_builder *b, const nm_air_module_t *m) {
    nir_def *address=m->pointer_table ? table_address(b,m,272) : nir_imm_int64(b,NM_BUFFER_VA(31)+4112);
    return nir_load_global(b,3,32,address,.align_mul=4);
}

// Keep BRW's metadata independent of the compiler allocation context. Only
// these two relocation IDs have a value supplied by the Metal encoder.
bool nm_copy_table_relocs(struct nm_table_relocs *dst, const struct brw_stage_prog_data *stage) {
    if (!dst || !stage->num_relocs) return true;
    if (!stage->relocs || dst->entries) return false;
    for (unsigned i=0; i<stage->num_relocs; i++) {
        const struct intel_shader_reloc *r=stage->relocs+i;
        if ((r->id!=NM_TABLE_LOW && r->id!=NM_TABLE_HIGH) ||
            r->type!=INTEL_SHADER_RELOC_TYPE_MOV_IMM || (r->offset&7) ||
            r->offset>stage->program_size || stage->program_size-r->offset<16) return false;
    }
    size_t bytes=sizeof(*dst->entries)*stage->num_relocs;
    dst->entries=malloc(bytes);
    if (!dst->entries) return false;
    memcpy(dst->entries,stage->relocs,bytes);
    dst->count=stage->num_relocs;
    return true;
}

typedef struct aggregate {
    nir_def *field[17], **nested[17];
    unsigned texture[17], sampler[17];
    struct aggregate **child;
    unsigned chunks;
} aggregate;

typedef struct pointer_slot {
    nir_variable *owner, *target;
    unsigned offset;
    struct pointer_slot *next;
} pointer_slot;

typedef struct {
    pointer_slot *slots;
    unsigned remaining, next_sampler, buffers;
    bool wrote_image, tensors, fragments;
    unsigned *global_sampler;
    nir_def **initialized;
    nir_variable *rt[8];
} inline_state;

typedef struct {
    nir_variable *temp;
    bool shared, table, visible;
    // Closed set of possible module helpers, indexed by helper_index - 1.
    uint64_t *targets;
    unsigned short rows, cols, depth;
    bool transpose;
    unsigned stack_offset; // UINT32_MAX when dynamic
} storage;

typedef struct {
    storage *mem;
    nir_def **v;
    aggregate *agg;
    unsigned *textures, *samplers;
} frame;

// Ordinary wide AIR vectors are unrelated to subgroup matrix fragments.
// Chunk them into NIR vec16 values, including one PHI per chunk.
static unsigned wide_chunks(unsigned width) {
    return width==32 || width==64 || width==128 ? width/16 : 0;
}

static bool wide_memory(nir_builder *b, aggregate *vec, storage ptr, nir_def *address,
                        unsigned bits, unsigned align_code, bool store) {
    if (!address || address->bit_size!=64 || (bits!=16 && bits!=32)) return false;
    for (unsigned j=0;j<vec->chunks;j++) {
        nir_def *base=nir_iadd_imm(b,address,j*16*(bits/8));
        nir_def *value=vec->field[j];
        if (store && (!value || value->num_components!=16 || value->bit_size!=bits)) return false;
        if (ptr.temp) {
            // LLVM encodes alignment as log2(bytes)+1. A dynamic GEP
            // is safe for word access only with a sufficient guarantee.
            if (ptr.stack_offset==UINT32_MAX ? align_code<3 : ptr.stack_offset%4) return false;
            nir_def *index=nir_ushr_imm(b,nir_u2u32(b,base),2);
            nir_def *words[16];
            if (store && bits==16) value=nir_bitcast_vector(b,value,32);
            for (unsigned k=0;k<bits/2;k++) {
                nir_def *at=nir_iadd_imm(b,index,k);
                if (store) nir_store_array_var(b,ptr.temp,at,nir_channel(b,value,k),1);
                else words[k]=nir_load_array_var(b,ptr.temp,at);
            }
            if (!store) {
                value=nir_vec(b,words,bits/2);
                vec->field[j]=bits==16 ? nir_bitcast_vector(b,value,16) : value;
            }
        } else if (!store) {
            nir_def *parts[4];
            for (unsigned k=0;k<4;k++) {
                nir_def *at=nir_iadd_imm(b,base,k*4*(bits/8));
                parts[k]=ptr.shared ? nir_load_shared(b,4,bits,nir_u2u32(b,at),.align_mul=bits/8) :
                    nir_load_global(b,4,bits,at,.align_mul=bits/8);
            }
            nir_def *lanes[16];
            for (unsigned k=0;k<16;k++) lanes[k]=nir_channel(b,parts[k/4],k%4);
            vec->field[j]=nir_vec(b,lanes,16);
        } else return false;
    }
    return true;
}

static nir_block *append_block(nir_builder *b) {
    nir_block *block = nir_block_create(b->impl);
    block->cf_node.parent = &b->impl->cf_node;
    exec_list_push_tail(&b->impl->body,&block->cf_node.node);
    return block;
}

// One bit per element in the half-open interval [0, end). Compare
// against the remaining count to avoid wrapping start + i at UINT_MAX.
static nir_def *edge_mask(nir_builder *b, nir_def *start, nir_def *end, unsigned lanes) {
    nir_def *remaining = nir_usub_sat(b,end,start);
    nir_def *count = nir_umin(b,remaining,nir_imm_int(b,lanes));
    return nir_u2u16(b,nir_iadd_imm(b,nir_ishl(b,nir_imm_int(b,1),count),-1));
}

// An inactive lane must never touch memory. A select after an unconditional
// load would still fault at the end of a buffer.
static nir_def *masked_access(nir_builder *b, nir_def *addr, nir_def *mask, nir_def *store,
                              bool shared, unsigned width, unsigned bits) {
    nir_def *values[16];
    nir_def *zero = nir_imm_zero(b,1,bits);
    for (unsigned j=0; j<width; j++) {
        nir_block *before = nir_cursor_current_block(b->cursor);
        nir_block *body = append_block(b), *join = append_block(b);
        nir_def *enabled = nir_ine_imm(b,nir_iand_imm(b,mask,1u<<j),0);
        nir_goto_if(b,body,enabled,join);
        b->cursor = nir_after_block(body);
        nir_def *ptr = nir_iadd_imm(b,addr,j*(bits/8));
        if (shared) ptr = nir_u2u32(b,ptr);
        if (store) {
            nir_def *value = nir_channel(b,store,j);
            if (shared) nir_store_shared(b,value,ptr,.align_mul=bits/8);
            else nir_store_global(b,value,ptr,.align_mul=bits/8);
        } else {
            nir_def *value = shared ? nir_load_shared(b,1,bits,ptr,.align_mul=bits/8)
                                    : nir_load_global(b,1,bits,ptr,.align_mul=bits/8);
            nir_phi_instr *phi = nir_phi_instr_create(b->shader);
            nir_def_init(&phi->instr,&phi->def,1,bits);
            nir_phi_instr_add_src(phi,before,zero);
            nir_phi_instr_add_src(phi,body,value);
            nir_instr_insert(nir_before_block(join),&phi->instr);
            values[j] = &phi->def;
        }
        nir_goto(b,join);
        b->cursor = nir_after_block(join);
    }
    return store ? NULL : nir_vec(b,values,width);
}

#include "air_tensor.h"

// Explicit offline linkage for MPS's named tensor callbacks. The host
// supplies one base and five signed byte strides per role. This specialization
// does not use the opaque resource context or the function-constant object.
static nir_def *strided_callback(nir_builder *b, const char *name, const nm_bc_inst_t *op,
                                 nir_def **v, unsigned width, unsigned bits) {
    static const char *roles[] = {"prefixPrimary_", "prefixSecondary_", "prefixTertiary_",
                                  "postfixPrimary_", "prefixQuaternary_", "postfixPrimaryAccumulate_",
                                  "prefixQuinary_", "prefixSenary_", "prefixSeptenary_", "prefixOctonary_"};
    unsigned role = 0;
    while (role < ARRAY_SIZE(roles) && strncmp(name,roles[role],strlen(roles[role]))) role++;
    if (role == ARRAY_SIZE(roles)) return NULL;
    bool accumulate = role == 5;
    const char *suffix = name + strlen(roles[role]);
    bool complex_pair = !strcmp(suffix,"cf.MTL_VISIBLE_FN_REF");
    if (op->count != (role == 3 || accumulate ? 5u+complex_pair : 4u)) return NULL;
    unsigned lanes = complex_pair ? 2 :
        (!strcmp(suffix,"4xf.MTL_VISIBLE_FN_REF") || !strcmp(suffix,"4xi.MTL_VISIBLE_FN_REF")) ? 4 : 1;
    unsigned size = !strcmp(suffix,"u8.MTL_VISIBLE_FN_REF") ? 8 :
                    !strcmp(suffix,"u16.MTL_VISIBLE_FN_REF") ? 16 :
                    (!strcmp(suffix,"i64.MTL_VISIBLE_FN_REF") ||
                     !strcmp(suffix,"u64.MTL_VISIBLE_FN_REF")) ? 64 : 32;
    if (lanes == 1 && size == 32 && strcmp(suffix,"f.MTL_VISIBLE_FN_REF") &&
        strcmp(suffix,"i.MTL_VISIBLE_FN_REF") && strcmp(suffix,"u.MTL_VISIBLE_FN_REF")) return NULL;
    nir_def *coord = v[op->ids[2]], *index = v[op->ids[3]];
    if (!coord || coord->num_components != 4 || coord->bit_size != 32 ||
        !index || index->num_components != 1 || index->bit_size != 32) return NULL;
    uint64_t desc = NM_BUFFER_VA(31)+16384+role*64;
    nir_def *addr = nir_load_global(b,1,64,nir_imm_int64(b,desc),.align_mul=8);
    for (unsigned j=0; j<5; j++) {
        nir_def *stride = nir_load_global(b,1,64,nir_imm_int64(b,desc+8*(j+1)),.align_mul=8);
        nir_def *component = j == 4 ? index : nir_channel(b,coord,j);
        addr = nir_iadd(b,addr,nir_imul(b,nir_i2i64(b,component),stride));
    }
    if (role == 3 || accumulate) {
        nir_def *value = v[op->ids[4]];
        if (complex_pair) {
            nir_def *imag = v[op->ids[5]];
            if (!value || !imag || value->num_components != 1 || imag->num_components != 1 ||
                value->bit_size != 32 || imag->bit_size != 32) return NULL;
            value = nir_vec2(b,value,imag);
        }
        if (op->dst_val || !value || value->num_components != lanes || value->bit_size != size) return NULL;
        if (accumulate) {
            if (!complex_pair && strcmp(suffix,"f.MTL_VISIBLE_FN_REF") && strcmp(suffix,"4xf.MTL_VISIBLE_FN_REF")) return NULL;
            for (unsigned j=0; j<lanes; j++)
                nir_global_atomic(b,32,nir_iadd_imm(b,addr,j*4),nir_channel(b,value,j),
                                  .atomic_op=nir_atomic_op_fadd);
        } else nir_store_global(b,value,addr,.align_mul=size/8);
        return nir_imm_true(b);
    }
    if (complex_pair) return nir_load_global(b,2,32,addr,.align_mul=4);
    if (!op->dst_val || width != lanes || bits != size) return NULL;
    return nir_load_global(b,width,bits,addr,.align_mul=bits/8);
}

static const nm_func_const_t *lookup_fc(const nm_specialization *spec, unsigned index) {
    for (size_t i=0; i<spec->count; i++)
        if (spec->entries[i].index == index) return spec->entries+i;
    return NULL;
}

static const nm_fc_decl *fc_global(const nm_air_module_t *m, unsigned id) {
    for (size_t i=0; i<m->constant_count; i++) {
        const nm_fc_decl *c = m->constants+i;
        if (c->initializer == id) return c;
    }
    return NULL;
}

static bool optional_fc(const nm_air_module_t *root, const nm_fc_decl *c) {
    for (unsigned h=0; h<=root->helper_count; h++) {
        const nm_air_module_t *m = h ? root->helpers+h-1 : root;
        for (unsigned i=0; i<m->inst_count; i++) {
            const nm_bc_inst_t *op = m->insts+i;
            if (op->kind != NM_OP_CALL || op->count != 1 ||
                strcmp(m->values[op->subop].name,"air.is_function_constant_defined")) continue;
            unsigned id = op->op0;
            if (m->values[id].cast_source) id = m->values[id].cast_source-1;
            if (fc_global(root,id)==c) return true;
        }
    }
    return false;
}

static nir_def *lower(nir_builder *b, const nm_air_module_t *root, const nm_air_module_t *m,
                      frame *caller, const nm_bc_inst_t *call, unsigned depth, inline_state *state,
                      const nm_air_module_t *vertex, nm_render_program *program) {
    if (root->specialization && !depth) {
        const nm_specialization *spec = root->specialization;
        if (!nm_valid_specialization(spec)) return NULL;
        for (size_t i=0; i<root->constant_count; i++) {
            const nm_fc_decl *c = root->constants+i;
            const nm_func_const_t *fc = lookup_fc(spec,c->index);
            if (!c->type || c->initializer == UINT32_MAX ||
                (fc ? fc->type != c->type : !optional_fc(root,c))) {
                snprintf(program->error,sizeof(program->error),"unresolved or invalid function constant %u",c->index);
                return NULL;
            }
        }
    }
    if (depth >= 16 || state->remaining < m->inst_count) {
        snprintf(program->error,sizeof(program->error),"inline budget depth=%u remaining=%u requested=%u",depth,state->remaining,m->inst_count);
        return NULL;
    }
    state->remaining -= m->inst_count;
    if (m->kernel_param_count != (call ? call->count : m->arg_count)) return NULL;
    // The intrinsic declarations belong to the module, including when
    // the fragment operations occur exclusively inside inlined helpers.
    if (!depth) {
        for (unsigned i=0;i<root->first_param_val_id;i++) {
            const char *name=root->values[i].name;
            if (!strncmp(name,COOP,sizeof(COOP)-1)) state->tensors=true;
            if (!strncmp(name,MATRIX8,sizeof(MATRIX8)-1)) state->fragments=true;
        }
    }
    bool tensors=state->tensors, fragments=state->fragments;
    // Helper-local SSA maps can be released immediately after inlining.
    // Nested field arrays and the NIR itself retain shader lifetime.
    void *scratch = ralloc_context(program->ctx);
    if (!scratch) return NULL;
    nir_def **v = rzalloc_array(scratch, nir_def *, m->value_count);
    if (!v) return NULL;
    bool vs = m->stage == NM_AIR_STAGE_VERTEX;
    aggregate *agg = rzalloc_array(scratch, aggregate, m->value_count);
    if (!agg) return NULL;
    unsigned linked = 0, varying = 0;
    bool standalone = !vertex;
    unsigned *textures = rzalloc_array(scratch, unsigned, m->value_count);
    unsigned *samplers = rzalloc_array(scratch, unsigned, m->value_count);
    if (!textures || !samplers) return NULL;
    bool cs = m->stage == NM_AIR_STAGE_KERNEL;
    // Explicit imageblocks use a 32x32 tile after the ordinary SLM region.
    // Determine the element stride before lowering any imageblock_data calls.
    unsigned tile_stride=0;
    if (cs) for (unsigned j=0;j<m->inst_count;j++) {
        const nm_bc_inst_t *inst=m->insts+j;
        if (inst->kind!=NM_OP_CALL || inst->subop>=m->value_count) continue;
        const char *fn=m->values[inst->subop].name;
        unsigned stride=!strcmp(fn,"air.write_imageblock_slice_to_texture_2d.i16.f32") ? 4 :
            !strcmp(fn,"air.write_imageblock_slice_to_texture_2d.i16.v4f32") ? 16 :
            !strcmp(fn,"air.write_imageblock_slice_to_texture_2d.i16.v4f16") ? 8 : 0;
        if (!stride) continue;
        if (tile_stride && stride!=tile_stride) return NULL;
        tile_stride=stride;
    }
    if (!tile_stride) tile_stride=8;
    storage *mem = rzalloc_array(scratch, storage, m->value_count);
    if (!mem) return NULL;
    frame local = {mem,v,agg,textures,samplers};
    bool external = call && root == m;
    if (call) {
        if (!external) for (unsigned i = 0; i < m->first_param_val_id; i++) {
            mem[i] = caller->mem[i];
            v[i] = caller->v[i];
            agg[i] = caller->agg[i];
            samplers[i] = caller->samplers[i];
            textures[i] = caller->textures[i];
        }
        for (unsigned i = 0; i < call->count; i++) {
            unsigned id = m->first_param_val_id + i, src = call->ids[i];
            // Helper IDs are local to their defining AIR module.
            if (external && caller->mem[src].targets) return NULL;
            mem[id] = caller->mem[src];
            v[id] = caller->v[src];
            agg[id] = caller->agg[src];
            textures[id] = caller->textures[src];
            samplers[id] = caller->samplers[src];
        }
    }
    for (unsigned i = 0; i < m->arg_count; i++) {
        const nm_air_arg_t *arg = &m->args[i];
        unsigned id = m->first_param_val_id + i;
        if (arg->param_index != i || arg->type_id >= m->type_count) return NULL;
        const nm_bc_type_t *t = &m->types[arg->type_id];
        snprintf(program->error, sizeof(program->error), "argument %u kind=%u", i, arg->kind);
        if (cs && arg->kind == NM_ARG_FUNCTION_TABLE) {
            if (!root->visible || root->visible_count > 32) {
                snprintf(program->error,sizeof(program->error),"unlinked visible function table");
                return NULL;
            }
            mem[id].table = true;
        } else if (cs && arg->kind == NM_ARG_IMAGEBLOCK) {
            // BTI 241 holds the per-workgroup tile atlas for implicit layout.
            v[id] = nir_imm_int64(b,241);
        } else if (cs && arg->kind == NM_ARG_TEXTURE && arg->array_ref && t->kind == NM_TY_PTR && !t->addr_space) {
            // array_ref is passed by address, with an external AIR64
            // descriptor for each argument (distinct from its texture BTIs).
            v[id] = nir_imm_int64(b,UINT64_C(0x20000000)+65536ull*i);
        } else if (cs && arg->kind == NM_ARG_BUFFER && t->kind == NM_TY_PTR) {
            if (t->addr_space == 3) {
                // Divide the offline 16 KiB dynamic area among all bindings.
                unsigned count = 0, ordinal = 0;
                for (unsigned j=0; j<m->arg_count; j++) {
                    const nm_air_arg_t *other = &m->args[j];
                    if (other->kind == NM_ARG_BUFFER && other->type_id < m->type_count &&
                        m->types[other->type_id].addr_space == 3) {
                        count++;
                        ordinal += j < i;
                    }
                }
                if (!count || count > 64) return NULL;
                b->shader->info.shared_size = 16384;
                mem[id].shared = true;
                v[id] = nir_imm_int64(b,ordinal * (256/count) * 64);
            } else {
                unsigned slot = arg->buffer_index;
                if (slot >= 31) return NULL;
                if (slot >= state->buffers) state->buffers = slot+1;
                v[id] = m->pointer_table ? nir_load_global(b,1,64,
                    table_address(b,m,8*slot),.align_mul=8) : slot < 4 ? nir_load_inline_data_intel(b,1,64,nir_imm_int(b,8*slot),.base=0) :
                                   nir_imm_int64(b,NM_BUFFER_VA(slot));
            }
        } else if (cs && arg->kind != NM_ARG_TEXTURE && arg->kind != NM_ARG_SAMPLER) {
            nir_def *value;
            switch (arg->kind) {
            case NM_ARG_THREAD_POSITION_IN_GRID: value = nir_load_global_invocation_id(b,32); break;
            case NM_ARG_THREAD_POSITION_IN_THREADGROUP: value = nir_load_local_invocation_id(b); break;
            case NM_ARG_THREADGROUP_POSITION_IN_GRID: value = nir_load_workgroup_id(b); break;
            case NM_ARG_QUAD_LANE: value = nir_iand_imm(b,nir_load_local_invocation_index(b),3); break;
            case NM_ARG_QUAD_ID: value = nir_ushr_imm(b,nir_load_local_invocation_index(b),2); break;
            case NM_ARG_LID: value = nir_load_local_invocation_index(b); break;
            case NM_ARG_SIZE: value = nir_load_workgroup_size(b); break;
            case NM_ARG_SIMD_WIDTH: value = nir_load_subgroup_size(b); break;
            case NM_ARG_THREADS_GRID: value = grid_extent(b,m); break;
            case NM_ARG_GRID: value = nir_load_global(b,3,32,m->pointer_table ? table_address(b,m,256) : nir_imm_int64(b,NM_BUFFER_VA(31)+4096),.align_mul=4); break;
            case NM_ARG_SGID: value = nir_load_subgroup_id(b); break;
            case NM_ARG_SGCOUNT: value = nir_load_num_subgroups(b); break;
            case NM_ARG_LANE: value = nir_load_subgroup_invocation(b); break;
            default: return NULL;
            }
            unsigned width = t->kind == NM_TY_VECTOR ? t->bits : 1;
            if (t->kind == NM_TY_VECTOR && t->elem_type < m->type_count) t = m->types+t->elem_type;
            if (!width || width > value->num_components || t->kind != NM_TY_INT ||
                (t->bits != 16 && t->bits != 32)) return NULL;
            v[id] = nir_u2uN(b,nir_trim_vector(b,value,width),t->bits);
        } else if (!cs && !vs && arg->kind == NM_ARG_TARGET && arg->buffer_index < 8) {
            unsigned width = t->kind == NM_TY_VECTOR ? t->bits : 1;
            unsigned elem = t->kind == NM_TY_VECTOR ? t->elem_type : arg->type_id;
            if (!width || width > 4 || elem >= m->type_count ||
                (m->types[elem].kind != NM_TY_FLOAT && m->types[elem].kind != NM_TY_HALF)) return NULL;
            nir_variable *rt = state->rt[arg->buffer_index];
            if (!rt) {
                rt = nir_variable_create(b->shader,nir_var_shader_out,glsl_vec_type(width),"fetch");
                rt->data.location = FRAG_RESULT_DATA0 + arg->buffer_index;
                state->rt[arg->buffer_index] = rt;
            }
            rt->data.fb_fetch_output = true;
            v[id] = nir_trim_vector(b,nir_load_var(b,rt),width);
            if (m->types[elem].kind == NM_TY_HALF) v[id] = nir_f2f16(b,v[id]);
        } else if (arg->kind == NM_ARG_BUFFER && (standalone || !arg->writable) && t->kind == NM_TY_PTR &&
            (t->addr_space == 1 || t->addr_space == 2) && arg->buffer_index < ((standalone || m->pointer_table) ? 31u : 8u)) {
            v[id] = m->pointer_table ? nir_load_global(b,1,64,
                table_address(b,m,8*arg->buffer_index),.align_mul=8) :
                nir_imm_int64(b, program->dual_texture ? NM_DUAL_BUFFER_VA(arg->buffer_index) : NM_BUFFER_VA(arg->buffer_index));
        } else if (!standalone && !program->vertex_fetch && vs && arg->kind == NM_ARG_ATTRIBUTE) {
            // Pull float attributes from two 16-byte slots per vertex in buffer 0.
            if (arg->buffer_index > 1 || t->kind != NM_TY_VECTOR ||
                (t->bits != 2 && t->bits != 4) || t->elem_type >= m->type_count ||
                m->types[t->elem_type].kind != NM_TY_FLOAT) return NULL;
            nir_def *offset = nir_imul_imm(b,nir_load_vertex_id_zero_base(b),32);
            nir_def *addr = nir_iadd_imm(b,nir_u2u64(b,offset),NM_BUFFER_VA(0)+16*arg->buffer_index);
            v[id] = nir_load_global(b,t->bits,32,addr,.align_mul=16);
        } else if (((standalone || program->vertex_fetch) && vs && arg->kind == NM_ARG_ATTRIBUTE) ||
                   (standalone && !vs && arg->kind == NM_ARG_VARYING)) {
            unsigned width = t->kind == NM_TY_VECTOR ? t->bits : 1;
            unsigned elem = t->kind == NM_TY_VECTOR ? t->elem_type : arg->type_id;
            bool integer = vs && elem < m->type_count && m->types[elem].kind == NM_TY_INT && m->types[elem].bits == 32;
            if (elem >= m->type_count || (!integer && m->types[elem].kind != NM_TY_FLOAT && m->types[elem].kind != NM_TY_HALF) ||
                width < 1 || width > 4 || varying >= 16 || arg->buffer_index >= 16) return NULL;
            nir_variable *in = nir_variable_create(b->shader, nir_var_shader_in,
                integer ? glsl_ivec_type(width) : glsl_vec_type(width), arg->semantic);
            in->data.location = vs ? VERT_ATTRIB_GENERIC0 + arg->buffer_index : VARYING_SLOT_VAR0 + varying++;
            if (!vs) in->data.interpolation = arg->flat ? INTERP_MODE_FLAT : arg->linear ? INTERP_MODE_NOPERSPECTIVE : INTERP_MODE_SMOOTH;
            v[id] = nir_load_var(b, in);
            if (m->types[elem].kind == NM_TY_HALF) v[id] = nir_f2f16(b,v[id]);
        } else if (vs && (arg->kind == NM_ARG_VERTEX_ID || arg->kind == NM_ARG_INSTANCE_ID)) {
            if (t->kind != NM_TY_INT || (t->bits != 16 && t->bits != 32)) return NULL;
            nir_def *index = arg->kind == NM_ARG_VERTEX_ID ? nir_load_vertex_id_zero_base(b) :
                standalone ? nir_iadd(b,nir_load_instance_id(b),nir_load_base_instance(b)) :
                nir_load_instance_id(b); // Linked draws always have base instance zero.
            v[id] = nir_u2uN(b,index,t->bits);
        } else if (standalone && !vs && arg->kind == NM_ARG_POINT_COORD) {
            nir_variable *in = nir_variable_create(b->shader,nir_var_shader_in,glsl_vec2_type(),"point_coord");
            in->data.location = VARYING_SLOT_PNTC;
            in->data.interpolation = INTERP_MODE_NOPERSPECTIVE;
            v[id] = nir_load_var(b,in);
        } else if (!vs && arg->kind == NM_ARG_POSITION)
            v[id] = nir_load_frag_coord(b);
        else if (!vs && arg->kind == NM_ARG_VARYING) {
            unsigned slot = 0;
            while (slot < vertex->varying_count && strcmp(vertex->outputs[slot], arg->semantic))
                slot++;
            if (slot == vertex->varying_count || t->kind != NM_TY_VECTOR ||
                (t->bits != 2 && t->bits != 4) || t->elem_type >= m->type_count ||
                (m->types[t->elem_type].kind != NM_TY_FLOAT && m->types[t->elem_type].kind != NM_TY_HALF)) return NULL;
            const nm_bc_type_t *fn = &vertex->types[vertex->kernel_fn_type_id];
            if (fn->elem_type >= vertex->type_count) return NULL;
            const nm_bc_type_t *ret = &vertex->types[fn->elem_type];
            if (ret->kind != NM_TY_STRUCT || slot + 1 >= ret->param_count ||
                (linked & (1u << slot))) return NULL;
            unsigned field = vertex->func_params[ret->param_start + slot + 1];
            if (field >= vertex->type_count || vertex->types[field].kind != NM_TY_VECTOR ||
                vertex->types[field].bits != t->bits ||
                vertex->types[field].elem_type >= vertex->type_count ||
                vertex->types[vertex->types[field].elem_type].kind != m->types[t->elem_type].kind) return NULL;
            linked |= 1u << slot;
            nir_variable *in = nir_variable_create(b->shader, nir_var_shader_in,
                                                    glsl_vec_type(t->bits), arg->semantic);
            in->data.location = VARYING_SLOT_VAR0 + slot;
            in->data.interpolation = arg->flat ? INTERP_MODE_FLAT : arg->linear ? INTERP_MODE_NOPERSPECTIVE : INTERP_MODE_SMOOTH;
            v[id] = nir_load_var(b, in);
            if (m->types[t->elem_type].kind == NM_TY_HALF) v[id] = nir_f2f16(b,v[id]);
        } else if ((!vs || m->pointer_table) && (standalone || m->pointer_table || !arg->buffer_index || (program->dual_texture && arg->kind == NM_ARG_TEXTURE && arg->buffer_index == 1)) && t->kind == NM_TY_PTR && (!arg->writable || standalone)) {
            if (arg->kind == NM_ARG_TEXTURE && t->addr_space == 1 && (arg->buffer_index < 128 || (cs && arg->location_global && arg->buffer_index < 239))) {
                textures[id] = (m->texture_base ? m->texture_base : 1) + arg->buffer_index;
                v[id] = nir_imm_int64(b,textures[id]);
            }
            else if (arg->kind == NM_ARG_SAMPLER && t->addr_space == 2 && arg->buffer_index < 16) {
                samplers[id] = 1 + arg->buffer_index;
                v[id] = nir_imm_int64(b,arg->buffer_index);
                if (samplers[id] > state->next_sampler) state->next_sampler = samplers[id];
            }
            else return NULL;
        } else return NULL;
    }
    for (unsigned i = call && !external ? m->first_param_val_id : 0; i < m->value_count; i++) {
        const nm_bc_value_t *value = &m->values[i];
        // Linked programs bind one global sampler, or two for dual-texture draws.
        // The sampler descriptor is external state, never baked into the ISA.
        if (value->cast_source) {
            unsigned global = value->cast_source - 1;
            if (global >= m->value_count) return NULL;
            const nm_bc_value_t *source = m->values + global;
            // A constant bitcast of a threadgroup global retains its SLM offset.
            if (tensors && standalone && source->initializer && source->type_id<m->type_count &&
                m->types[source->type_id].kind==NM_TY_STRUCT && v[global]) {
                v[i]=v[global];
                continue;
            }
            if ((cs && mem[global].shared) || (standalone && source->gep_base)) {
                v[i]=v[global];
                mem[i]=mem[global];
                continue;
            }
            if (!standalone && strcmp(source->name,"__air_sampler_state")) {
                // AIR uniquifies constexpr samplers with a decimal suffix.
                const char prefix[] = "__air_sampler_state.";
                if (strncmp(source->name,prefix,sizeof(prefix)-1)) continue;
                const char *suffix = source->name + sizeof(prefix)-1;
                if (!*suffix || suffix[strspn(suffix,"0123456789")]) continue;
            }
            // AIR also bitcasts function constants and implicit locations.
            // Those addresses must not consume any of the 16 sampler slots.
            if (strstr(source->name,"__metal_implicit_attr_int_expr_") ||
                strstr(source->name,".MTL_FC_INIT_")) {
                v[i] = v[global];
                continue;
            }
            unsigned init = source->initializer;
            if (global < root->first_param_val_id && init && init <= m->value_count &&
                m->values[init-1].is_const) {
                // The generic ABI requires explicit runtime sampler descriptors.
                if (root->pointer_table && strstr(source->name,"__air_sampler_state")) return NULL;
                if (!state->global_sampler[global] && state->next_sampler < 16)
                    state->global_sampler[global] = ++state->next_sampler;
                samplers[i] = state->global_sampler[global];
                if (!standalone && (!samplers[i] || samplers[i] > (program->dual_texture ? 2u : 1u))) return NULL;
                if (samplers[i]) v[i] = nir_imm_int64(b,samplers[i]-1);
            }
        }
        if (standalone && value->initializer && i < root->first_param_val_id &&
            value->type_id < m->type_count) {
            if (cs && value->global_as == 3) {
                unsigned align, bytes = layout(m,value->type_id,0,&align,UINT32_MAX,false);
                if (!bytes || !align || bytes > 32768) return NULL;
                unsigned off = (b->shader->info.shared_size + align - 1) & ~(align - 1);
                if (off > 32768-bytes) return NULL;
                b->shader->info.shared_size = off + bytes;
                mem[i].shared = true;
                v[i] = nir_imm_int64(b,off);
            } else if ((cs && value->global_as == 2 && m->types[value->type_id].bits != 8) ||
                       m->types[value->type_id].kind == NM_TY_STRUCT ||
                       m->types[value->type_id].kind == NM_TY_ARRAY ||
                       m->types[value->type_id].bits == 16 ||
                       m->types[value->type_id].bits == 32)
                v[i] = nir_imm_int64(b,UINT64_C(0x10000000)+65536ull*i);
        }
        if (standalone && value->gep_base && value->gep_base <= i) {
            // Host materializes initialized constant objects in a separate
            // address range, indexed by module-global SSA ID.
            unsigned base = value->gep_base-1;
            // A constant bitcast changes the view used for GEP, never the
            // address of the backing global. Use the explicit GEP type.
            if (m->values[base].cast_source) base=m->values[base].cast_source-1;
            if (base>=root->first_param_val_id) return NULL;
            if (m->values[base].initializer) {
                if (!v[base]) v[base] = nir_imm_int64(b,UINT64_C(0x10000000)+65536ull*base);
                nm_bc_inst_t expr = {.op0=base,.dst_type=value->gep_type,.count=value->num_indices};
                memcpy(expr.ids,value->indices,sizeof(value->indices));
                v[i] = gep(b,m,&expr,v,NULL,false);
                mem[i] = mem[base];
            }
        }
        if (!value->is_const) continue;
        if (value->type_id >= m->type_count) return NULL;
        const nm_bc_type_t *t = &m->types[value->type_id];
        if (t->kind == NM_TY_PTR && !value->const_i64) {
            v[i] = nir_imm_int64(b,0);
            mem[i].shared = t->addr_space == 3;
        }
        if (t->kind==NM_TY_VECTOR && wide_chunks(t->bits) && !(fragments && t->bits==64)) {
            if (t->elem_type>=m->type_count) return NULL;
            unsigned bits=m->types[t->elem_type].bits;
            if (bits!=16 && bits!=32) continue;
            agg[i].chunks=wide_chunks(t->bits);
            for (unsigned j=0;j<agg[i].chunks;j++) {
                nir_def *lanes[16];
                for (unsigned k=0;k<16;k++) {
                    unsigned idx=j*16+k;
                    lanes[k]=nir_imm_intN_t(b,idx<64 ? value->lanes[idx] : 0,bits);
                }
                agg[i].field[j]=nir_vec(b,lanes,16);
            }
            continue;
        }
        if (t->kind == NM_TY_VECTOR && (t->bits <= 4 || t->bits == 8 || t->bits == 16 || (fragments && t->bits==64)) && t->elem_type < m->type_count) {
            nir_def *lanes[16];
            unsigned bits = m->types[t->elem_type].bits;
            if (!t->bits || (bits != 1 && bits != 8 && bits != 16 && bits != 32 && bits != 64)) {
                snprintf(program->error,sizeof(program->error),"unsupported vector element type %u",t->elem_type);
                return NULL;
            }
            unsigned components=t->bits==64 ? 2 : t->bits;
            for (unsigned j = 0; j < components; j++)
                lanes[j] = nir_imm_intN_t(b, value->lanes[j], bits);
            v[i] = nir_vec(b, lanes, components);
        } else if (t->kind == NM_TY_STRUCT && t->param_count <= 17) {
            // Zero aggregate or an undef aggregate used as an insertvalue base.
            for (unsigned j = 0; j < t->param_count; j++) {
                unsigned ty = m->func_params[t->param_start+j];
                if (ty >= m->type_count) return NULL;
                const nm_bc_type_t *field = &m->types[ty];
                if (field->kind==NM_TY_ARRAY && field->bits && field->bits<=16 &&
                    field->elem_type<m->type_count) {
                    const nm_bc_type_t *elem=m->types+field->elem_type;
                    if (elem->kind!=NM_TY_INT && elem->kind!=NM_TY_FLOAT &&
                        elem->kind!=NM_TY_HALF && elem->kind!=NM_TY_BFLOAT) continue;
                    if (elem->bits!=8 && elem->bits!=16 && elem->bits!=32) continue;
                    agg[i].nested[j]=rzalloc_array(program->ctx,nir_def *,16);
                    if (!agg[i].nested[j]) return NULL;
                    nir_def *zero=nir_imm_zero(b,1,elem->bits);
                    for (unsigned k=0;k<field->bits;k++) agg[i].nested[j][k]=zero;
                    continue;
                }
                unsigned width = field->kind == NM_TY_VECTOR ? field->bits : 1;
                if (field->kind == NM_TY_VECTOR && field->elem_type < m->type_count)
                    field = &m->types[field->elem_type];
                if (width && width <= 4 && (field->kind == NM_TY_FLOAT || field->kind == NM_TY_HALF))
                    agg[i].field[j] = nir_imm_zero(b,width,field->bits);
            }
        } else if (t->kind == NM_TY_FLOAT || t->kind == NM_TY_HALF || t->kind == NM_TY_BFLOAT || t->kind == NM_TY_INT) {
            v[i] = nir_imm_intN_t(b, value->const_i64, t->bits);
        }
    }
    // AIR static_init loads the initializer symbols and may derive several
    // globals from one Metal index. A straight-line constructor dominates
    // the entry. Its stores define SSA values, never external GPU addresses.
    if (!depth && root->specialization && root->static_init) {
        // Multiple translation units require constructor ordering from global_ctors.
        if (root->static_init_count != 1) return NULL;
        const nm_air_module_t *init = root->static_init;
        state->initialized = rzalloc_array(program->ctx,nir_def *,root->first_param_val_id);
        nm_bc_inst_t invoke = {.kind=NM_OP_CALL};
        if (!state->initialized || init->block_count!=1 || init->kernel_param_count ||
            !lower(b,root,init,&local,&invoke,1,state,vertex,program)) return NULL;
    }
    // Inline directly into the caller CFG. A call may split its block,
    // so PHI inputs must use the actual exit block of each predecessor.
    unsigned block = 0, n = m->block_count;
    if (!n || n > 16384) return NULL;
    nir_block **blocks = rzalloc_array(scratch, nir_block *, n);
    nir_block **exits = rzalloc_array(scratch, nir_block *, n);
    if (!blocks || !exits) return NULL;
    blocks[0] = nir_cursor_current_block(b->cursor);
    for (unsigned i = 1; i < n; i++) {
        blocks[i] = nir_block_create(b->impl);
        blocks[i]->cf_node.parent = &b->impl->cf_node;
        exec_list_push_tail(&b->impl->body, &blocks[i]->cf_node.node);
    }
    // Visit dominators before their users even when AIR serializes a
    // dominated block first. PHIs are wired after the final block.
    unsigned *start = rzalloc_array(scratch,unsigned,n+1);
    unsigned *order = rzalloc_array(scratch,unsigned,n);
    bool *seen = rzalloc_array(scratch,bool,n);
    nir_block ***edges = rzalloc_array(scratch,nir_block **,n);
    unsigned *case_head = NULL;
    if (!start || !order || !seen || !edges) return NULL;
    unsigned ends = 0;
    for (unsigned i=0; i<m->inst_count; i++) {
        nm_bc_op_kind_t kind = m->insts[i].kind;
        if (kind == NM_OP_BR || kind == NM_OP_SWITCH || kind == NM_OP_UNREACHABLE || kind == NM_OP_RET) {
            if (ends >= n) return NULL;
            start[++ends] = i+1;
        }
    }
    if (ends != n || start[n] != m->inst_count) return NULL;
    unsigned tail = 1;
    seen[0] = true;
    for (unsigned i=0; i<tail; i++) {
        const nm_bc_inst_t *term = m->insts+start[order[i]+1]-1;
        if (term->kind == NM_OP_RET || term->kind == NM_OP_UNREACHABLE) continue;
        unsigned successors = term->kind == NM_OP_SWITCH ? term->count/2+1 : term->count == 3 ? 2 : 1;
        for (unsigned j=0; j<successors; j++) {
            unsigned to = !j ? term->subop : term->kind == NM_OP_SWITCH ? term->ids[2*j-1] : term->flags;
            if (to >= n) return NULL;
            if (!seen[to]) { seen[to]=true; order[tail++]=to; }
        }
    }
    if (tail != n) return NULL;
    static const char *ops[] = {"?", "CAST", "GEP", "LOAD", "STORE", "BINOP", "RET",
        "INSERTELEMENT","EXTRACTELEMENT","SHUFFLEVECTOR","INSERTVAL","EXTRACTVAL",
        "CALL","CMP2","SELECT","BR","PHI","NEG","ALLOCA","SWITCH","FREEZE","UNREACHABLE"};
    nir_block *return_block = NULL;
    nir_def *returned = NULL;
    unsigned return_id = 0;
    unsigned next = 0;
    for (unsigned step = 0, i = 0; step < m->inst_count; step++, i++) {
        if (i == start[block+1]) {
            block = order[++next];
            b->cursor = nir_after_block(blocks[block]);
            i = start[block];
        }
        const nm_bc_inst_t *op = &m->insts[i];
        if (op->op0 >= m->value_count || op->op1 >= m->value_count ||
            op->op2 >= m->value_count || op->dst_val >= m->value_count) return NULL;
        nir_def *a = v[op->op0], *r = v[op->op1], *res = NULL;
        snprintf(program->error, sizeof(program->error), "#%u %s subop=%u %s", i,
                 ops[op->kind], op->subop, op->kind == NM_OP_CALL ? m->values[op->subop].name : "");
        if (block >= n || op->dst_type >= m->type_count) return NULL;
        const nm_bc_type_t *dst = m->types + op->dst_type;
        unsigned width = dst->kind == NM_TY_VECTOR ? dst->bits : 1;
        if (fragments && width==64) width=2;
        if (dst->kind == NM_TY_VECTOR && dst->elem_type < m->type_count) dst = m->types + dst->elem_type;
        nir_def *z = v[op->op2];
        switch (op->kind) {
        case NM_OP_SWITCH: {
            if (!a || a->num_components != 1) return NULL;
            edges[block] = rzalloc_array(scratch,nir_block *,n);
            if (!case_head) case_head = rzalloc_array(scratch,unsigned,n);
            if (!edges[block] || !case_head) return NULL;
            // Link equal destinations in AIR order. Emit one predecessor
            // per distinct target without rescanning the suffix for each.
            // Zero terminates each chain, so encode operand positions + 1.
            unsigned next_case[ARRAY_SIZE(op->ids)/2];
            for (unsigned end=op->count; end; end-=2) {
                unsigned to = op->ids[end-1];
                if (to == op->subop) continue;
                next_case[end/2-1] = case_head[to];
                case_head[to] = end-1;
            }
            for (unsigned j=0; j<op->count; j+=2) {
                unsigned to = op->ids[j+1];
                if (!case_head[to]) continue;
                nir_def *test = NULL;
                for (unsigned pos=case_head[to]; pos; pos=next_case[(pos-1)/2]) {
                    unsigned k = pos-1;
                    nir_def *match = nir_ieq_imm(b,a,m->values[op->ids[k]].const_i64);
                    test = test ? nir_ior(b,test,match) : match;
                }
                case_head[to] = 0;
                nir_block *other = append_block(b);
                edges[block][to] = nir_cursor_current_block(b->cursor);
                nir_goto_if(b,blocks[to],test,other);
                b->cursor = nir_after_block(other);
            }
            edges[block][op->subop] = nir_cursor_current_block(b->cursor);
            nir_goto(b,blocks[op->subop]);
            continue;
        }
        case NM_OP_BR:
            if (op->count == 3 && (!a || a->bit_size != 1 || a->num_components != 1)) return NULL;
            exits[block] = nir_cursor_current_block(b->cursor);
            if (op->count == 3) nir_goto_if(b,blocks[op->subop],a,blocks[op->flags]);
            else nir_goto(b,blocks[op->subop]);
            continue;
        case NM_OP_PHI: {
            if (wide_chunks(width) && (dst->bits==16 || dst->bits==32)) {
                aggregate *out=&agg[op->dst_val];
                out->chunks=wide_chunks(width);
                for (unsigned j=0;j<out->chunks;j++) {
                    nir_phi_instr *phi=nir_phi_instr_create(b->shader);
                    nir_def_init(&phi->instr,&phi->def,16,dst->bits);
                    out->field[j]=&phi->def;
                }
                continue;
            }
            // Mirror the materialized fields of a dominating predecessor.
            // Deferred wiring below checks every incoming edge, including
            // loop backedges. Texture status is never synthesized.
            if (dst->kind==NM_TY_STRUCT || dst->kind==NM_TY_ARRAY) {
                if (!block) return NULL;
                aggregate *out=&agg[op->dst_val], *seed=NULL;
                for (unsigned j=0;j<op->count;j+=2) {
                    if (op->ids[j]>=m->value_count) return NULL;
                    aggregate *src=&agg[op->ids[j]];
                    if (src->field[0] || src->nested[0]) { seed=src; break; }
                }
                if (!seed) return NULL;
                for (unsigned f=0;f<17;f++) {
                    if (seed->nested[f]) {
                        out->nested[f]=rzalloc_array(program->ctx,nir_def *,16);
                        if (!out->nested[f]) return NULL;
                    }
                    for (unsigned k=0;k<=(seed->nested[f] ? 16u : 0u);k++) {
                        nir_def *value=k ? seed->nested[f][k-1] : seed->field[f];
                        if (!value) continue;
                        nir_phi_instr *part=nir_phi_instr_create(b->shader);
                        nir_def_init(&part->instr,&part->def,value->num_components,value->bit_size);
                        if (k) out->nested[f][k-1]=&part->def;
                        else out->field[f]=&part->def;
                    }
                }
                continue;
            }
            if (!block || !width || (width > 4 && width != 8 && width != 16) || !dst->bits) return NULL;
            nir_phi_instr *phi = nir_phi_instr_create(b->shader);
            nir_def_init(&phi->instr,&phi->def,width,dst->bits);
            // Shared pointers are byte offsets, including on loop backedges.
            mem[op->dst_val].shared = dst->kind == NM_TY_PTR && dst->addr_space == 3;
            // A private loop induction pointer can only move within one
            // allocation. Seed from the preheader, then verify every edge.
            if (dst->kind == NM_TY_PTR && !dst->addr_space) {
                mem[op->dst_val].stack_offset=UINT32_MAX;
                for (unsigned j=0; j<op->count; j+=2) {
                    if (op->ids[j] >= m->value_count) return NULL;
                    if (mem[op->ids[j]].temp) mem[op->dst_val].temp = mem[op->ids[j]].temp;
                }
            }
            res = &phi->def;
            break;
        }
        case NM_OP_CMP: res = compare(b,op->subop,a,r); break;
        case NM_OP_SELECT:
            // A closed set of internal functions uses module IDs plus one.
            // Zero is reserved for the null function pointer.
            if (cs && (dst->kind==NM_TY_FUNC || (dst->kind==NM_TY_PTR &&
                dst->elem_type<m->type_count && m->types[dst->elem_type].kind==NM_TY_FUNC))) {
                unsigned type=dst->kind==NM_TY_FUNC ? op->dst_type : dst->elem_type;
                nir_def *choices[2]={a,r};
                unsigned words = root->helper_count / 64 + 1;
                uint64_t *targets = rzalloc_array(program->ctx, uint64_t, words);
                if (!targets) return NULL;
                for (unsigned j=0;j<2;j++) {
                    unsigned id=j ? op->op1 : op->op0;
                    const nm_bc_value_t *value=m->values+id;
                    if (value->type_id>=m->type_count) return NULL;
                    const nm_bc_type_t *t=m->types+value->type_id;
                    if (mem[id].targets) {
                        for (unsigned k=0; k<words; k++) targets[k] |= mem[id].targets[k];
                        if ((t->kind==NM_TY_FUNC ? value->type_id : t->elem_type)!=type) return NULL;
                    } else if (t->kind==NM_TY_FUNC) {
                        if (value->type_id!=type || id>=root->first_param_val_id) return NULL;
                        unsigned h = root->values[id].helper_index;
                        if (!h || h > root->helper_count) return NULL;
                        targets[(h-1)/64] |= UINT64_C(1) << ((h-1)%64);
                        choices[j]=nir_imm_int64(b,id+1);
                    } else if (t->kind!=NM_TY_PTR || t->elem_type!=type ||
                               (!value->is_const || value->const_i64)) return NULL;
                }
                if (!choices[0] || !choices[1] || !z || z->bit_size!=1 || z->num_components!=1) return NULL;
                mem[op->dst_val].targets=targets;
                res=nir_bcsel(b,z,choices[0],choices[1]);
                break;
            }
            if (!a || !r || !z || z->bit_size != 1 || a->bit_size != r->bit_size || a->num_components != r->num_components ||
                (z->num_components != 1 && z->num_components != a->num_components)) return NULL;
            if (mem[op->op0].temp != mem[op->op1].temp ||
                mem[op->op0].shared != mem[op->op1].shared) return NULL;
            mem[op->dst_val] = mem[op->op0];
            if (mem[op->op0].stack_offset!=mem[op->op1].stack_offset)
                mem[op->dst_val].stack_offset=UINT32_MAX;
            res = nir_bcsel(b,z,a,r);
            break;
        case NM_OP_FREEZE:
            // Constants (including undef) already have concrete bits here.
            if (agg[op->op0].field[0]) {
                agg[op->dst_val] = agg[op->op0];
                continue;
            }
            res = a;
            mem[op->dst_val] = mem[op->op0];
            break;
        case NM_OP_NEG: if (a && !op->subop) res = nir_fneg(b,a); break;
        case NM_OP_ALLOCA: {
            unsigned align, size = layout(m,op->dst_type,0,&align,UINT32_MAX,fragments);
            uint64_t count;
            if (!scalar_uint(a,&count)) {
                snprintf(program->error,sizeof(program->error),"dynamic alloca requires a size bound");
                return NULL;
            }
            if (!size || size>262144 || count>262144/size) {
                snprintf(program->error,sizeof(program->error),"ALLOCA operands=%u x %llu",size,(unsigned long long)count);
                return NULL;
            }
            if (count) size *= count;
            mem[op->dst_val].stack_offset = 0;
            mem[op->dst_val].temp = nir_local_variable_create(b->impl,
                glsl_array_type(glsl_uint_type(),(size+3)/4,0),"stack");
            res = nir_imm_int64(b,0);
            break;
        }
        case NM_OP_GEP:
            mem[op->dst_val] = mem[op->op0];
            res = gep(b,m,op,v,mem[op->op0].temp ? &mem[op->dst_val].stack_offset : NULL,fragments);
            break;
        case NM_OP_STORE: {
            if (agg[op->op1].chunks) {
                aggregate *vec=&agg[op->op1];
                if (!vec->field[0] || !wide_memory(b,vec,mem[op->op0],a,vec->field[0]->bit_size,op->flags,true)) return NULL;
                continue;
            }
            if (m==root->static_init && root->specialization) {
                if (!r || op->op0>=root->first_param_val_id || m->values[op->op0].global_as!=2 ||
                    !state->initialized) return NULL;
                state->initialized[op->op0]=r;
                continue;
            }
            if (!a || !r || a->bit_size != 64 || r->bit_size < 8) return NULL;
            storage ptr = mem[op->op0];
            if (ptr.temp) {
                // A private pointer stored in a struct carries an allocation
                // identity as well as its SSA byte offset. Reject ambiguous slots.
                if (mem[op->op1].temp) {
                    if (ptr.stack_offset==UINT32_MAX || r->bit_size!=64 || r->num_components!=1) return NULL;
                    pointer_slot *slot=state->slots;
                    while (slot && (slot->owner!=ptr.temp || slot->offset!=ptr.stack_offset)) slot=slot->next;
                    if (slot && slot->target!=mem[op->op1].temp) return NULL;
                    if (!slot) {
                        slot=ralloc(program->ctx,pointer_slot);
                        if (!slot) return NULL;
                        *slot=(pointer_slot){ptr.temp,mem[op->op1].temp,ptr.stack_offset,state->slots};
                        state->slots=slot;
                    }
                }
                if (r->bit_size == 64) {
                    if (r->num_components > 8 || r->num_components == 3) return NULL;
                    r = nir_bitcast_vector(b,r,32);
                }
                if (r->bit_size > 32) return NULL;
                for (unsigned j=0; j<r->num_components; j++) {
                    nir_def *off = nir_iadd_imm(b,nir_u2u32(b,a),j*(r->bit_size/8));
                    nir_def *idx = nir_ushr_imm(b,off,2);
                    nir_def *value = nir_u2u32(b,nir_channel(b,r,j));
                    if (r->bit_size < 32) {
                        nir_def *shift = nir_ishl_imm(b,nir_iand_imm(b,off,3),3);
                        nir_def *mask = nir_ishl(b,nir_imm_int(b,(1u<<r->bit_size)-1),shift);
                        nir_def *old = nir_load_array_var(b,ptr.temp,idx);
                        value = nir_ior(b,nir_iand(b,old,nir_inot(b,mask)),nir_ishl(b,value,shift));
                    }
                    nir_store_array_var(b,ptr.temp,idx,value,1);
                }
            } else if (ptr.shared)
                nir_store_shared(b,r,nir_u2u32(b,a),.align_mul=r->bit_size/8);
            else nir_store_global(b,r,a,.align_mul=r->bit_size/8);
            continue;
        }
        case NM_OP_LOAD: {
            if (wide_chunks(width)) {
                aggregate *vec=&agg[op->dst_val];
                vec->chunks=wide_chunks(width);
                if (!wide_memory(b,vec,mem[op->op0],a,dst->bits,op->flags,false)) return NULL;
                continue;
            }
            if (state->initialized && op->op0<root->first_param_val_id && state->initialized[op->op0]) {
                res=state->initialized[op->op0];
                if (res->num_components!=width || res->bit_size!=dst->bits) return NULL;
                break;
            }
            const nm_fc_decl *decl = root->specialization ? fc_global(root,op->op0) : NULL;
            if (decl) {
                const nm_func_const_t *fc = lookup_fc(root->specialization,decl->index);
                if (width != nm_fc_width(decl->type) || dst->bits != nm_fc_bits(decl->type)) return NULL;
                if (!fc) res = nir_undef(b,width,dst->bits);
                else res = nm_fc_immediate(b,fc);
                break;
            }
            // A specialization must not fall through to the corpus ABI for
            // an unresolved static initializer or derived constant.
            if (root->specialization && op->op0<root->first_param_val_id &&
                m->values[op->op0].global_as==2 && m->values[op->op0].initializer) {
                snprintf(program->error,sizeof(program->error),"unresolved constant global %u",op->op0);
                return NULL;
            }
            // The host materializes post-initialization function constants.
            // A byte per global SSA ID keeps all alternatives live in the ISA.
            const nm_bc_value_t *ptr = &m->values[op->op0];
            if (!a && root->bool_constants && op->op0 < root->first_param_val_id &&
                root->bool_constants[op->op0] && ptr->initializer && ptr->global_as == 2 &&
                dst->kind == NM_TY_INT && dst->bits == 8) {
                res = nir_imm_intN_t(b,root->bool_constants[op->op0] - 1,8);
                break;
            }
            if (!a && standalone && ptr->initializer && op->op0 < 4096 &&
                ptr->global_as == 2 && dst->kind == NM_TY_INT && dst->bits == 8)
                a = nir_imm_int64(b,NM_BUFFER_VA(31) + op->op0);
            if (!a) snprintf(program->error, sizeof(program->error),
                "#%u LOAD unresolved pointer %%%u (global initializer=%u, bits=%u)",
                i, op->op0, m->values[op->op0].initializer, dst->bits);
            if (a && a->bit_size==64 && width==1 && dst->kind==NM_TY_INT && dst->bits==1 &&
                !mem[op->op0].temp && !mem[op->op0].shared) {
                // AIR stores i1 in a byte. Padding bits are not part of the value.
                nir_def *byte=nir_load_global(b,1,8,a,.align_mul=1);
                res=nir_ine_imm(b,nir_iand_imm(b,byte,1),0);
                break;
            }
            if (!a || a->bit_size != 64 || !width || (width > 4 && width != 8 && width != 16) ||
                (dst->bits != 8 && dst->bits != 16 && dst->bits != 32 && dst->bits != 64)) return NULL;
            // The pointee address space is independent of the pointer slot's storage.
            if (dst->kind==NM_TY_PTR) mem[op->dst_val].shared=dst->addr_space==3;
            if (mem[op->op0].temp) {
                if (dst->kind==NM_TY_PTR && !dst->addr_space)
                    for (pointer_slot *s=state->slots;s;s=s->next)
                        if (s->owner==mem[op->op0].temp && s->offset==mem[op->op0].stack_offset) {
                            mem[op->dst_val].temp=s->target;
                            mem[op->dst_val].stack_offset=UINT32_MAX;
                        }
                if (dst->bits == 64) {
                    if (width > 8 || width == 3) return NULL;
                    nir_def *words[16];
                    nir_def *base = nir_ushr_imm(b,nir_u2u32(b,a),2);
                    for (unsigned j=0; j<2*width; j++)
                        words[j] = nir_load_array_var(b,mem[op->op0].temp,nir_iadd_imm(b,base,j));
                    res = nir_bitcast_vector(b,nir_vec(b,words,2*width),64);
                    break;
                }
                nir_def *lanes[16];
                for (unsigned j=0; j<width; j++) {
                    nir_def *off = nir_iadd_imm(b,nir_u2u32(b,a),j*(dst->bits/8));
                    nir_def *word = nir_load_array_var(b,mem[op->op0].temp,nir_ushr_imm(b,off,2));
                    if (dst->bits < 32)
                        word = nir_ushr(b,word,nir_ishl_imm(b,nir_iand_imm(b,off,3),3));
                    lanes[j] = nir_u2uN(b,word,dst->bits);
                }
                res = nir_vec(b,lanes,width);
            } else if (mem[op->op0].shared)
                res = nir_load_shared(b,width,dst->bits,nir_u2u32(b,a),.align_mul=dst->bits/8);
            else res = nir_load_global(b,width,dst->bits,a,.align_mul=dst->bits/8);
            break;
        }
        case NM_OP_CAST:
            if (!a || (dst->bits != 1 && dst->bits != 8 && dst->bits != 16 &&
                       dst->bits != 32 && dst->bits != 64)) return NULL;
            uint64_t constant;
            if (tensors && op->subop<=1 && width==1 && dst->bits>1 && scalar_uint(a,&constant)) {
                res=nir_imm_intN_t(b,constant,dst->bits);
                break;
            }
            switch (op->subop) {
            case 0:
                res = dst->bits == 1 ? nir_ine_imm(b,nir_iand_imm(b,a,1),0) : nir_u2uN(b,a,dst->bits);
                break;
            case 1:
                res = a->bit_size == 1 ? nir_b2iN(b,a,dst->bits) : nir_u2uN(b,a,dst->bits);
                break;
            case 2:
                // i1 sign-extends to all ones. Keep boolean conversion explicit
                // so BRW's bool32 pass cannot turn it into a narrowing i2i.
                res = a->bit_size == 1 ? nir_ineg(b,nir_b2iN(b,a,dst->bits)) : nir_i2iN(b,a,dst->bits);
                break;
            case 3: res = nir_f2uN(b,a,dst->bits); break;
            case 4: res = nir_f2iN(b,a,dst->bits); break;
            case 5: res = nir_u2fN(b,a,dst->bits); break;
            case 6: res = nir_i2fN(b,a,dst->bits); break;
            case 7: case 8: {
                unsigned ty = m->values[op->op0].type_id;
                if (ty >= m->type_count) return NULL;
                if (m->types[ty].kind == NM_TY_VECTOR) ty = m->types[ty].elem_type;
                if (ty >= m->type_count) return NULL;
                if (dst->kind == NM_TY_BFLOAT && a->bit_size == 32) res = pack_bfloat(b,a);
                else if (m->types[ty].kind == NM_TY_BFLOAT && dst->bits == 32)
                    res = nir_ishl_imm(b,nir_u2u32(b,a),16);
                else res = nir_f2fN(b,a,dst->bits);
                break;
            }
            case 9: case 10: // LLVM ptrtoint, inttoptr respectively
                if (a->num_components != 1 || width != 1 || mem[op->op0].temp ||
                    (op->subop==9 ? dst->kind!=NM_TY_INT : dst->kind!=NM_TY_PTR || !dst->addr_space))
                    return NULL;
                mem[op->dst_val].shared=op->subop==10 && dst->addr_space==3;
                res = nir_u2uN(b,a,dst->bits);
                break;
            case 11:
                if (a->bit_size*a->num_components != dst->bits*width) return NULL;
                res = nir_bitcast_vector(b,a,dst->bits);
                mem[op->dst_val] = mem[op->op0];
                break;
            default: return NULL;
            }
            break;
        case NM_OP_BINOP:
            if (!a || !r || a->bit_size != r->bit_size) return NULL;
            switch (op->subop) {
            case 0: case 1: case 2: case 4: {
                if (op->dst_type >= m->type_count || a->num_components != r->num_components)
                    return NULL;
                const nm_bc_type_t *t = &m->types[op->dst_type];
                if (t->kind == NM_TY_VECTOR && t->elem_type < m->type_count)
                    t = &m->types[t->elem_type];
                if (t->kind == NM_TY_BFLOAT) {
                    a = nir_ishl_imm(b,nir_u2u32(b,a),16);
                    r = nir_ishl_imm(b,nir_u2u32(b,r),16);
                    res = pack_bfloat(b,op->subop == 0 ? nir_fadd(b,a,r) : op->subop == 1 ?
                                      nir_fsub(b,a,r) : op->subop == 2 ? nir_fmul(b,a,r) : nir_fdiv(b,a,r));
                } else if (t->kind == NM_TY_FLOAT || t->kind == NM_TY_HALF)
                    res = op->subop == 0 ? nir_fadd(b,a,r) : op->subop == 1 ? nir_fsub(b,a,r) :
                          op->subop == 2 ? nir_fmul(b,a,r) : nir_fdiv(b,a,r);
                else if (t->kind == NM_TY_INT && op->subop == 4) res = nir_idiv(b,a,r);
                else if (t->kind == NM_TY_INT && op->subop <= 2)
                    res = op->subop == 0 ? nir_iadd(b,a,r) : op->subop == 1 ? nir_isub(b,a,r) : nir_imul(b,a,r);
                break;
            }
            case 6: res = dst->kind == NM_TY_INT ? nir_irem(b,a,r) : nir_frem(b,a,r); break;
            case 5: res = nir_umod(b,a,r); break;
            case 3: res = nir_udiv(b,a,r); break;
            case 9: res = nir_ishr(b,a,nir_u2u32(b,r)); break;
            case 7: {
                uint64_t x,y;
                if (tensors && a->bit_size==32 && scalar_uint(a,&x) && scalar_uint(r,&y) && y<32)
                    res=nir_imm_int(b,(uint32_t)x<<y);
                else res=nir_ishl(b,a,nir_u2u32(b,r));
                break;
            }
            case 8: res = nir_ushr(b,a,nir_u2u32(b,r)); break;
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
            if (agg[op->op0].chunks) {
                aggregate *src=&agg[op->op0], *out=&agg[op->dst_val];
                nir_def *index=insert ? z : r;
                if (!index || index->num_components!=1 || (insert && (!r || r->num_components!=1))) return NULL;
                if (insert) *out=*src;
                if (idx->is_const) {
                    if ((uint64_t)idx->const_i64>=16*src->chunks) return NULL;
                    unsigned j=idx->const_i64/16, k=idx->const_i64%16;
                    if (insert) out->field[j]=nir_vector_insert_imm(b,src->field[j],r,k);
                    else res=nir_channel(b,src->field[j],k);
                } else {
                    index=nir_u2u32(b,index);
                    nir_def *chunk=nir_ushr_imm(b,index,4), *lane=nir_iand_imm(b,index,15);
                    for (unsigned j=0;j<src->chunks;j++) {
                        nir_def *match=nir_ieq_imm(b,chunk,j), *part=src->field[j];
                        if (insert) out->field[j]=nir_bcsel(b,match,nir_vector_insert(b,part,r,lane),part);
                        else res=j ? nir_bcsel(b,match,part,res) : part;
                    }
                    if (!insert) res=nir_vector_extract(b,res,lane);
                }
                if (insert) continue;
                break;
            }
            if (insert && a && r && z && !idx->is_const && r->num_components == 1 && z->num_components == 1) {
                res = nir_vector_insert(b,a,r,nir_u2u32(b,z));
                break;
            }
            if (!insert && a && r && !idx->is_const && r->num_components == 1) {
                res = nir_vector_extract(b,a,nir_u2u32(b,r));
                break;
            }
            if (!a || !idx->is_const || (uint64_t)idx->const_i64 >= a->num_components)
                return NULL;
            if (insert && (!r || r->num_components != 1)) return NULL;
            res = insert ? nir_vector_insert_imm(b, a, r, idx->const_i64)
                         : nir_channel(b, a, idx->const_i64);
            break;
        }
        case NM_OP_SHUFFLE: {
            const nm_bc_value_t *mask = &m->values[op->op2];
            if (!mask->is_const || !a || !r || (width > 4 && width != 8 && width != 16) || r->num_components != a->num_components)
                return NULL;
            nir_def *lanes[16];
            for (unsigned j = 0; j < width; j++) {
                unsigned k = mask->lanes[j];
                unsigned len = a->num_components;
                unsigned ty=m->values[op->op0].type_id;
                if (fragments && ty<m->type_count && m->types[ty].kind==NM_TY_VECTOR &&
                    m->types[ty].bits==64 && len==2) {
                    if (k%64>=2 || k>=128) return NULL;
                    k=k%64+(k/64)*2;
                }
                if (k >= 2*len) return NULL;
                lanes[j] = nir_channel(b, k < len ? a : r, k % len);
            }
            res = nir_vec(b, lanes, width);
            break;
        }
        case NM_OP_INSERT_VALUE:
            if (!r || op->subop >= 17 || op->count>1) return NULL;
            if (op->count) {
                // Copy only the modified path. Older SSA aggregates can
                // remain live across a helper return.
                if (!op->flags || op->flags>16 || op->ids[0]>=16) return NULL;
                aggregate *base=&agg[op->op0], *out=&agg[op->dst_val];
                *out=*base;
                aggregate *child=rzalloc(program->ctx,aggregate);
                if (!child) return NULL;
                if (base->child && base->child[op->subop]) *child=*base->child[op->subop];
                out->child=rzalloc_array(program->ctx,aggregate *,17);
                if (!out->child) return NULL;
                if (base->child) memcpy(out->child,base->child,17*sizeof(*out->child));
                out->child[op->subop]=child;
                nir_def **fields=rzalloc_array(program->ctx,nir_def *,16);
                if (!fields) return NULL;
                unsigned j=op->flags-1;
                if (child->nested[j]) memcpy(fields,child->nested[j],16*sizeof(*fields));
                child->nested[j]=fields;
                fields[op->ids[0]]=r;
                continue;
            }
            if (op->flags) {
                // Keep nested fields separate from the outer stage outputs.
                if (op->flags > 16) return NULL;
                agg[op->dst_val] = agg[op->op0];
                nir_def **fields = rzalloc_array(program->ctx,nir_def *,16);
                if (!fields) return NULL;
                if (agg[op->op0].nested[op->subop])
                    memcpy(fields,agg[op->op0].nested[op->subop],16*sizeof(*fields));
                agg[op->dst_val].nested[op->subop] = fields;
                fields[op->flags-1] = r;
                continue;
            }
            agg[op->dst_val] = agg[op->op0];
            agg[op->dst_val].field[op->subop] = r;
            agg[op->dst_val].texture[op->subop] = textures[op->op1];
            agg[op->dst_val].sampler[op->subop] = samplers[op->op1];
            continue;
        case NM_OP_CALL: {
            const char *name = m->values[op->subop].name;
            unsigned h=op->subop<root->first_param_val_id ? root->values[op->subop].helper_index : 0;
            const nm_air_module_t *helper=h ? root->helpers+h-1 : NULL;
            for (unsigned k=0; k<op->count; k++) if (op->ids[k] >= m->value_count) return NULL;
            if (op->count==2 && a && r && a->bit_size==16 && r->bit_size==16 &&
                !strcmp(name,"llvm.smax.i16")) {
                res=nir_imax(b,a,r);
                break;
            }
            if (cs && !op->count && !strcmp(name,"air.get_null_simdgroup_event")) {
                res=nir_imm_int64(b,0);
                break;
            }
            if (cs && op->count==1 && a && a->bit_size==64 && !strcmp(name,"air.is_null_simdgroup_event")) {
                res=nir_ieq_imm(b,a,0);
                break;
            }
            if (cs && op->count==2 && !strcmp(name,"air.wait_simdgroup_events")) {
                nir_barrier(b,.execution_scope=SCOPE_SUBGROUP,.memory_scope=SCOPE_SUBGROUP,
                            .memory_semantics=NIR_MEMORY_ACQ_REL,.memory_modes=nir_var_mem_shared);
                continue;
            }
            if (cs && !strcmp(name,"air.simdgroup_async_copy_2d.p3i8.p1i8")) {
                res=copy_tile(b,op,&local);
                break;
            }
            if (cs && op->count==3 && width==2 &&
                ((dst->kind==NM_TY_FLOAT && !strcmp(name,"llvm.agx2.f32matmad4x4.v2f32")) ||
                 (dst->kind==NM_TY_HALF && !strcmp(name,"llvm.agx2.f16matmad4x4.v2f16")))) {
                res=matrix4(b,a,r,z,dst->bits);
                break;
            }
            if (cs && op->count==3 && (!strcmp(name,"llvm.agx2.f32matmad8x8.v2f32") ||
                                          !strcmp(name,"llvm.agx2.f16matmad8x8.v2f16"))) {
                res=matrix8(b,dst->bits==32 ? "multiply_accumulate.v64f32.v64f32.v64f32.v64f32" :
                            "multiply_accumulate.v64f16.v64f16.v64f16.v64f16",3,a,r,z,dst->bits);
                break;
            }
            if (cs && fragments && !strncmp(name,MATRIX8 "load.",sizeof(MATRIX8 "load.")-1)) {
                res=matrix8_access(b,op,&local,false,dst->bits);
                break;
            }
            if (cs && fragments && !strncmp(name,MATRIX8 "store.",sizeof(MATRIX8 "store.")-1)) {
                if (!a || !matrix8_access(b,op,&local,true,a->bit_size)) return NULL;
                continue;
            }
            if (cs && fragments && width==2 && !strncmp(name,MATRIX8,sizeof(MATRIX8)-1)) {
                res=matrix8(b,name+sizeof(MATRIX8)-1,op->count,a,r,z,dst->bits);
                break;
            }
            if (cs && op->count==2 && a && r && r->num_components==1 &&
                (!strcmp(name,"air.quad_broadcast.f16") || !strcmp(name,"air.quad_broadcast.f32") ||
                 !strcmp(name,"air.quad_broadcast.u.i16") || !strcmp(name,"air.quad_broadcast.v2f16") ||
                 !strcmp(name,"air.quad_broadcast.v2f32") || !strcmp(name,"air.quad_broadcast.u.v2i16"))) {
                nir_def *base=nir_iand_imm(b,nir_load_subgroup_invocation(b),~3u);
                res=nir_shuffle(b,a,nir_ior(b,base,nir_iand_imm(b,nir_u2u32(b,r),3)));
                break;
            }
            if (cs && (!strcmp(name,"air.init_strided_private_tensor.i32.global") ||
                       !strcmp(name,"air.init_strided_private_tensor.i32.local"))) {
                if (!init_tensor(b,op,&local)) return NULL;
                continue;
            }
            if (cs && !strncmp(name,RUN_COOP,sizeof(RUN_COOP)-1)) {
                if (!run_tensor(b,op,name+sizeof(RUN_COOP)-1,&local)) return NULL;
                continue;
            }
            if (cs && !strncmp(name,COOP,sizeof(COOP)-1)) {
                if (!cooperative(b,op,name+sizeof(COOP)-1,&local,&res)) return NULL;
                if (!op->dst_val && !res) continue;
                break;
            }
            if (cs && !strcmp(name,"air.slice_private_tensor_private_tensor.s.i32")) {
                if (!slice_tensor(b,op,&local)) return NULL;
                continue;
            }
            if (cs && !strcmp(name,"air.get_extent_private_tensor.i32")) {
                uint64_t rank,dim;
                storage from=mem[op->op0];
                if (op->count!=3 || !scalar_uint(r,&rank) || rank!=2 || !scalar_uint(z,&dim) ||
                    dim>=2 || !from.temp || from.stack_offset || glsl_get_length(from.temp->type)<6) return NULL;
                res=nir_load_array_var(b,from.temp,nir_imm_int(b,2+dim));
                break;
            }
            if (cs && !strcmp(name,"air.get_descriptor_size_tensor")) {
                uint64_t rank, stride;
                if (op->count!=2 || !scalar_uint(a,&rank) || rank!=2 ||
                    !scalar_uint(r,&stride) || stride!=4) return NULL;
                res=nir_imm_intN_t(b,32,16);
                break;
            }
            if (op->count==1 && a && a->bit_size==8 && a->num_components==width &&
                dst->kind==NM_TY_HALF && !strncmp(name,"air.convert.f.",14)) {
                const char *prefix=width==1 ? "air.convert.f.f16.f." :
                    width==4 ? "air.convert.f.v4f16.f.v4" :
                    width==8 ? "air.convert.f.v8f16.f.v8" : NULL;
                if (prefix && !strncmp(name,prefix,strlen(prefix))) {
                    const char *type=name+strlen(prefix);
                    if (!strcmp(type,"f8e5m2")) {
                        res=nir_ishl_imm(b,nir_u2u16(b,a),8);
                        break;
                    }
                    if (!strcmp(type,"f8e4m3") || !strcmp(type,"f8e4m3fn")) {
                        res=nir_f2f16(b,matrix_operand(b,a,type));
                        break;
                    }
                }
            }
            if (op->count==1 && a && a->bit_size==8 && a->num_components==1 &&
                !strcmp(name,"air.convert.f.f32.f.f8e5m2")) {
                res = matrix_operand(b,a,"f8e5m2");
                break;
            }
            if (cs && width==8 && dst->bits==32 && !strncmp(name,"air.simdgroup_matrix_",21)) {
                res = matrix_mad(b,m,op,name,v);
                break;
            }
            if (cs && a && op->count==1 && a->bit_size==1 && a->num_components==1 &&
                !strcmp(name,"air.simd_any")) {
                res = nir_vote_any(b,1,a);
                break;
            }
            if (cs && (!strcmp(name,"llvm.agx3.edgecheck") || !strcmp(name,"llvm.agx3.wide.edgecheck"))) {
                if (op->count!=3 || !a || !z || a->num_components!=1 || z->num_components!=1 ||
                    a->bit_size!=32 || z->bit_size!=32 || width!=1 || dst->bits!=16 ||
                    !m->values[op->op1].is_const || m->values[op->op1].const_i64) return NULL;
                res = edge_mask(b,a,z,!strcmp(name,"llvm.agx3.edgecheck") ? 4 : 16);
                break;
            }
            if (cs && !strncmp(name,"llvm.agx3.",10) && strstr(name,".with.emask.")) {
                bool store = !op->dst_val, shared = mem[op->op0].shared;
                if (op->count!=(store ? 5u : 4u) || !a || !r || a->bit_size!=64 ||
                    a->num_components!=1 || mem[op->op0].temp) return NULL;
                nir_def *mask = store ? z : r;
                unsigned lanes = store ? r->num_components : width;
                unsigned bits = store ? r->bit_size : dst->bits;
                if (!mask || mask->bit_size!=16 || mask->num_components!=1 ||
                    (!store && dst->kind!=NM_TY_INT) || (bits!=8 && bits!=16 && bits!=32) ||
                    (lanes!=1 && lanes!=2 && lanes!=4 && lanes!=8 && lanes!=16)) return NULL;
                char intrinsic[80];
                snprintf(intrinsic,sizeof(intrinsic),"llvm.agx3.%s%s.with.emask.%s.v%ui%u",
                         lanes>4 ? "wide." : "",store ? "store" : "load",
                         shared ? "local" : "global",lanes,bits);
                const nm_bc_value_t *channels=m->values+op->ids[op->count-2];
                const nm_bc_value_t *stride=m->values+op->ids[op->count-1];
                if (strcmp(name,intrinsic) || !channels->is_const ||
                    channels->const_i64!=(lanes>4 ? lanes-1 : (1u<<lanes)-1) ||
                    !stride->is_const || stride->const_i64!=bits/8) return NULL;
                res = masked_access(b,a,mask,store ? r : NULL,shared,lanes,bits);
                if (store) continue;
                break;
            }
            if (cs && !op->count && !strcmp(name,"air.simd_is_first") && width==1 && dst->bits==1) {
                res = nir_elect(b,1);
                break;
            }
            if (op->count==3 && !strcmp(name,"llvm.fshl.i32")) {
                if (!a || !r || !z || a->bit_size!=32 || r->bit_size!=32 || z->bit_size!=32 ||
                    a->num_components!=1 || r->num_components!=1 || z->num_components!=1) return NULL;
                nir_def *shift = nir_iand_imm(b,z,31);
                nir_def *lo = nir_ushr(b,r,nir_isub(b,nir_imm_int(b,32),shift));
                res = nir_bcsel(b,nir_ieq_imm(b,shift,0),a,nir_ior(b,nir_ishl(b,a,shift),lo));
                break;
            }
            if (cs && root->strided_callbacks && !helper && strstr(name,".MTL_VISIBLE_FN_REF")) {
                res = strided_callback(b,name,op,v,width,dst->bits);
                if (res && !op->dst_val) continue;
                if (res && dst->kind == NM_TY_STRUCT && dst->param_count == 2 && res->num_components == 2) {
                    for (unsigned j=0;j<2;j++) {
                        unsigned ty = m->func_params[dst->param_start+j];
                        if (ty >= m->type_count || m->types[ty].kind != NM_TY_FLOAT) return NULL;
                        agg[op->dst_val].field[j] = nir_channel(b,res,j);
                    }
                    continue;
                }
                break;
            }
            if (cs && op->count == 2 && mem[op->op0].table && r &&
                !strcmp(name,"air.get_function_pointer_visible_function_table")) {
                if (r->num_components != 1 || r->bit_size != 32) return NULL;
                // Preserve the runtime index through the function pointer bitcast.
                mem[op->dst_val].visible = true;
                res = nir_u2u64(b,r);
                break;
            }
            if (cs && mem[op->subop].visible && root->visible) {
                unsigned ty = m->values[op->subop].type_id;
                unsigned count = root->visible_count;
                nir_def *index = v[op->subop];
                if (!index || !op->dst_val || !width || width > 4 ||
                    (dst->kind != NM_TY_FLOAT && dst->kind != NM_TY_HALF && dst->kind != NM_TY_INT))
                    return NULL;
                nir_block *join = count ? append_block(b) : NULL;
                nir_phi_instr *phi = NULL;
                if (join) {
                    phi = nir_phi_instr_create(b->shader);
                    nir_def_init(&phi->instr,&phi->def,width,dst->bits);
                }
                for (unsigned j=0; j<(count ? count : 1); j++) {
                    const nm_air_module_t *target = root->visible+j;
                    if (target->stage != NM_AIR_STAGE_UNKNOWN || target->helper_count || target->visible ||
                        ty >= m->type_count || m->types[ty].kind != NM_TY_PTR ||
                        !same_type(m,m->types[ty].elem_type,target,target->kernel_fn_type_id,0)) {
                        snprintf(program->error,sizeof(program->error),"visible signature mismatch");
                        return NULL;
                    }
                    nir_block *next_case = NULL;
                    if (join) {
                        nir_block *body = append_block(b);
                        next_case = append_block(b);
                        nir_goto_if(b,body,nir_ieq_imm(b,index,j),next_case);
                        b->cursor = nir_after_block(body);
                    }
                    inline_state nested = *state;
                    nested.global_sampler = rzalloc_array(program->ctx,unsigned,target->first_param_val_id);
                    if (!nested.global_sampler) return NULL;
                    res = lower(b,target,target,&local,op,depth+1,&nested,vertex,program);
                    state->remaining = nested.remaining;
                    state->next_sampler = nested.next_sampler;
                    if (!res || res->num_components != width || res->bit_size != dst->bits) return NULL;
                    if (join) {
                        nir_phi_instr_add_src(phi,nir_cursor_current_block(b->cursor),res);
                        nir_goto(b,join);
                        b->cursor = nir_after_block(next_case);
                    }
                }
                if (join) {
                    // Unbound indices return zero without executing a target.
                    nir_def *zero = nir_imm_zero(b,width,dst->bits);
                    nir_phi_instr_add_src(phi,nir_cursor_current_block(b->cursor),zero);
                    nir_goto(b,join);
                    nir_instr_insert(nir_before_block(join),&phi->instr);
                    b->cursor = nir_after_block(join);
                    res = &phi->def;
                }
                break;
            }
            if (mem[op->subop].targets) {
                if (op->dst_val || !v[op->subop]) return NULL;
                unsigned type=m->values[op->subop].type_id;
                if (type>=m->type_count) return NULL;
                if (m->types[type].kind==NM_TY_PTR) type=m->types[type].elem_type;
                nir_block *join=append_block(b);
                for (unsigned j=0;j<root->helper_count;j++) {
                    const nm_air_module_t *target=root->helpers+j;
                    // Same signature alone does not make a function reachable.
                    if (!(mem[op->subop].targets[j/64] & (UINT64_C(1) << (j%64)))) continue;
                    if (target->kernel_fn_type_id!=type) return NULL;
                    nir_block *body=append_block(b), *next_case=append_block(b);
                    nir_goto_if(b,body,nir_ieq_imm(b,v[op->subop],target->kernel_fn_val_id+1),next_case);
                    b->cursor=nir_after_block(body);
                    if (!lower(b,root,target,&local,op,depth+1,state,vertex,program)) return NULL;
                    nir_goto(b,join);
                    b->cursor=nir_after_block(next_case);
                }
                // Calling null is undefined in AIR. Do not execute any helper.
                nir_jump(b,nir_jump_halt);
                b->cursor=nir_after_block(join);
                continue;
            }
            if (helper) {
                if (helper->kernel_param_count != op->count) return NULL;
                res = lower(b,root,helper,&local,op,depth+1,state,vertex,program);
                if (!op->dst_val && res) continue;
                if (res && (dst->kind==NM_TY_STRUCT || dst->kind==NM_TY_ARRAY) &&
                    (agg[op->dst_val].field[0] || agg[op->dst_val].child || agg[op->dst_val].nested[0])) continue;
                break;
            }
            if (root->specialization && op->count==1 && a && a->bit_size==8 &&
                a->num_components==1 && dst->bits==8 &&
                !strcmp(name,"air.normalize_function_constant_predicate.i8")) {
                res = nir_b2i8(b,nir_ine_imm(b,a,0));
                break;
            }
            if ((cs || root->specialization) && op->count == 1 && !strcmp(name,"air.is_function_constant_defined")) {
                // A separate byte table tracks presence independently of value.
                unsigned id = op->op0;
                if (m->values[id].cast_source) id = m->values[id].cast_source-1;
                if (root->specialization) {
                    const nm_fc_decl *decl = fc_global(root,id);
                    if (!decl) return NULL;
                    res = nir_imm_bool(b,lookup_fc(root->specialization,decl->index)!=NULL);
                    break;
                }
                if (id >= root->first_param_val_id || id >= 4096 || !m->values[id].initializer) return NULL;
                nir_def *flag = nir_load_global(b,1,8,nir_imm_int64(b,NM_BUFFER_VA(31)+8192+id),.align_mul=1);
                res = nir_ine_imm(b,flag,0);
                break;
            }
            // assume conveys optimizer knowledge only, with no runtime effect.
            if (op->count == 1 && !strcmp(name,"llvm.assume") && a && a->bit_size == 1) continue;
            if (op->count == 4 && !strcmp(name,"llvm.memset.p0i8.i64")) {
                const nm_bc_value_t *len = m->values+op->op2, *vol = m->values+op->ids[3];
                nir_variable *to = mem[op->op0].temp;
                unsigned offset=mem[op->op0].stack_offset;
                if (!a || !to || offset==UINT32_MAX ||
                    !r || r->bit_size != 8 || r->num_components != 1 ||
                    !len->is_const || (uint64_t)len->const_i64 > 16384 ||
                    (uint64_t)len->const_i64 + offset > 4ull*glsl_get_length(to->type) ||
                    !vol->is_const || vol->const_i64) return NULL;
                nir_def *word = nir_imul_imm(b,nir_u2u32(b,r),0x01010101);
                // Preserve bytes outside the half-open range in edge words.
                unsigned end=offset+len->const_i64;
                for (unsigned pos=offset; pos<end;) {
                    unsigned bytes=MIN2(4-pos%4,end-pos);
                    nir_def *index=nir_imm_int(b,pos/4), *value=word;
                    if (bytes!=4) {
                        uint32_t mask=((1u<<(8*bytes))-1)<<(8*(pos%4));
                        nir_def *old=nir_load_array_var(b,to,index);
                        value=nir_ior(b,nir_iand_imm(b,old,~mask),nir_iand_imm(b,word,mask));
                    }
                    nir_store_array_var(b,to,index,value,1);
                    pos+=bytes;
                }
                continue;
            }
            if (op->count == 4 && !strcmp(name,"llvm.memcpy.p1i8.p1i8.i64")) {
                const nm_bc_value_t *len = m->values+op->op2, *vol = m->values+op->ids[3];
                if (!a || !r || a->bit_size != 64 || r->bit_size != 64 ||
                    mem[op->op0].temp || mem[op->op1].temp || mem[op->op0].shared || mem[op->op1].shared ||
                    !len->is_const || (uint64_t)len->const_i64 > 1024 ||
                    !vol->is_const || vol->const_i64) return NULL;
                // memcpy has disjoint ranges but no implicit alignment guarantee.
                for (int j=0; j<len->const_i64; j++) {
                    nir_def *byte = nir_load_global(b,1,8,nir_iadd_imm(b,r,j),.align_mul=1);
                    nir_store_global(b,byte,nir_iadd_imm(b,a,j),.align_mul=1);
                }
                continue;
            }
            if (op->count == 4 && (!strcmp(name,"llvm.memcpy.p3i8.p0i8.i64") ||
                                   !strcmp(name,"llvm.memcpy.p1i8.p0i8.i64"))) {
                bool shared = !strcmp(name,"llvm.memcpy.p3i8.p0i8.i64");
                const nm_bc_value_t *len = m->values+op->op2, *vol = m->values+op->ids[3];
                nir_variable *from = mem[op->op1].temp;
                if (!a || !r || mem[op->op0].shared != shared || (!shared && (mem[op->op0].temp || a->bit_size != 64)) || !from || !len->is_const ||
                    (uint64_t)len->const_i64 > 1024 || !vol->is_const || vol->const_i64) return NULL;
                for (int j=0; j<len->const_i64; j++) {
                    nir_def *src = nir_iadd_imm(b,nir_u2u32(b,r),j);
                    nir_def *word = nir_load_array_var(b,from,nir_ushr_imm(b,src,2));
                    nir_def *shift = nir_ishl_imm(b,nir_iand_imm(b,src,3),3);
                    nir_def *byte = nir_u2u8(b,nir_ushr(b,word,shift));
                    if (shared) nir_store_shared(b,byte,nir_iadd_imm(b,nir_u2u32(b,a),j),.align_mul=1);
                    else nir_store_global(b,byte,nir_iadd_imm(b,a,j),.align_mul=1);
                }
                continue;
            }
            if (cs && op->count == 4 && !strcmp(name,"llvm.memset.p1i8.i64")) {
                const nm_bc_value_t *len=m->values+op->op2, *vol=m->values+op->ids[3];
                if (!a || !r || r->bit_size!=8 || a->bit_size!=64 || mem[op->op0].shared ||
                    mem[op->op0].temp || !len->is_const || (uint64_t)len->const_i64>256 ||
                    !vol->is_const || vol->const_i64) return NULL;
                // Device byte ranges have no implied alignment.
                for (int j=0;j<len->const_i64;j++)
                    nir_store_global(b,r,nir_iadd_imm(b,a,j),.align_mul=1);
                continue;
            }
            if (op->count == 4 && !strcmp(name,"llvm.memcpy.p0i8.p0i8.i64")) {
                const nm_bc_value_t *len = m->values+op->op2, *vol = m->values+op->ids[3];
                nir_variable *to = mem[op->op0].temp, *from = mem[op->op1].temp;
                unsigned global=m->values[op->op1].cast_source;
                bool constant=tensors && global && global<=m->value_count && m->values[global-1].initializer;
                if (!a || !r || !to || (!from && !constant) || !len->is_const || len->const_i64 % 4 ||
                    (uint64_t)len->const_i64 > 16384 || !vol->is_const || vol->const_i64) return NULL;
                nir_def *di = nir_ushr_imm(b,nir_u2u32(b,a),2);
                nir_def *si = nir_ushr_imm(b,nir_u2u32(b,r),2);
                for (int j=0; j<len->const_i64/4; j++)
                    nir_store_array_var(b,to,nir_iadd_imm(b,di,j),
                        from ? nir_load_array_var(b,from,nir_iadd_imm(b,si,j)) :
                               nir_load_global(b,1,32,nir_iadd_imm(b,r,j*4),.align_mul=1),1);
                continue;
            }
            if (op->count == 2 && (!strcmp(name,"llvm.lifetime.start.p0i8") ||
                                   !strcmp(name,"llvm.lifetime.end.p0i8"))) continue;
            if (standalone && !op->count && (!strcmp(name,"air.get_null_texture_2d") ||
                                              !strcmp(name,"air.get_null_texture_3d"))) {
                // Reserve a host-bound null surface for optional resources.
                textures[op->dst_val] = 240;
                res = nir_imm_int64(b,240);
                break;
            }
            if (cs && a && r && op->count == 2 &&
                (!strcmp(name,"air.quad_shuffle_down.u.i32") || !strcmp(name,"air.quad_shuffle.v2f32") || !strcmp(name,"air.quad_shuffle.s.i32") ||
                 !strcmp(name,"air.quad_shuffle_down.u.v4i32") || !strcmp(name,"air.quad_shuffle.u.i32") ||
                 !strcmp(name,"air.quad_shuffle_up.f32") || !strcmp(name,"air.quad_shuffle.f32") ||
                 !strcmp(name,"air.quad_shuffle_down.v4f32") || !strcmp(name,"air.quad_shuffle_down.f32") ||
                 !strcmp(name,"air.quad_shuffle_rotate_down.f32") || !strcmp(name,"air.quad_shuffle_rotate_down.v4f32"))) {
                nir_def *lane = nir_load_subgroup_invocation(b);
                nir_def *delta = nir_u2u32(b,r);
                nir_def *offset = !strncmp(name,"air.quad_shuffle.",17) ? delta :
                    strstr(name,"_up.") ? nir_isub(b,lane,delta) : nir_iadd(b,lane,delta);
                res = nir_shuffle(b,a,nir_ior(b,nir_iand_imm(b,lane,~3u),nir_iand_imm(b,offset,3)));
                break;
            }
            if (cs && a && op->count == 1 && a->bit_size == 1 && !strcmp(name,"air.simd_all")) {
                res = nir_vote_all(b,1,a);
                break;
            }
            if (cs && a && op->count == 1 && a->bit_size == 1 && !strcmp(name,"air.simd_ballot.i64")) {
                res = nir_ballot(b,1,64,a);
                break;
            }
            if (cs && a && r && op->count == 2 && (!strcmp(name,"air.simd_shuffle.u.i32") || !strcmp(name,"air.simd_shuffle.f32"))) {
                res = nir_shuffle(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && a && op->count == 1 && (!strcmp(name,"air.simd_prefix_exclusive_sum.u.i32") ||
                                              !strcmp(name,"air.simd_prefix_exclusive_sum.u.i16"))) {
                res = nir_exclusive_scan(b,a,.reduction_op=nir_op_iadd);
                break;
            }
            if (cs && a && r && op->count == 2 && (!strcmp(name,"air.simd_shuffle_xor.f32") ||
                !strcmp(name,"air.simd_shuffle_xor.v2f32"))) {
                res = nir_shuffle_xor(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && op->count==2 && a && r && a->bit_size==64 && r->bit_size==64 &&
                a->num_components==1 && r->num_components==1 && !strcmp(name,"air.store.device_coherent.i64.p1i64")) {
                nir_store_global(b,a,r,.align_mul=8,.access=ACCESS_COHERENT|ACCESS_VOLATILE);
                continue;
            }
            if (cs && op->count==1 && a && a->bit_size==64 && a->num_components==1 &&
                !strcmp(name,"air.load.device_coherent.i64.p1i64")) {
                res = nir_load_global(b,1,64,a,.align_mul=8,.access=ACCESS_COHERENT|ACCESS_VOLATILE);
                break;
            }
            if (cs && op->count == 2 && a && r && r->bit_size == 64 && a->bit_size == 32 &&
                (!strcmp(name,"air.store.device_coherent.f32.p1f32") ||
                 !strcmp(name,"air.store.device_coherent.i32.p1i32"))) {
                nir_store_global(b,a,r,.align_mul=4,.access=ACCESS_COHERENT|ACCESS_VOLATILE);
                continue;
            }
            if (cs && op->count == 1 && a && a->bit_size == 64 &&
                (!strcmp(name,"air.load.device_coherent.f32.p1f32") ||
                 !strcmp(name,"air.load.device_coherent.i32.p1i32"))) {
                res = nir_load_global(b,1,32,a,.align_mul=4,.access=ACCESS_COHERENT|ACCESS_VOLATILE);
                break;
            }
            if (cs && a && op->count == 1 && (!strcmp(name,"air.simd_sum.u.i32") || !strcmp(name,"air.simd_sum.u.i16"))) {
                res = nir_reduce(b,a,.reduction_op=nir_op_iadd);
                break;
            }
            if (cs && a && op->count == 1 &&
                (!strcmp(name,"air.simd_min.f32") || !strcmp(name,"air.simd_max.f32") || !strcmp(name,"air.simd_min.v3f32") || !strcmp(name,"air.simd_max.v3f32"))) {
                res = nir_reduce(b,a,.reduction_op=strstr(name,"min") ? nir_op_fmin : nir_op_fmax);
                break;
            }
            if (cs && a && r && op->count == 2 && (!strcmp(name,"air.simd_broadcast.u.i32") || !strcmp(name,"air.simd_broadcast.f32") || !strcmp(name,"air.simd_broadcast.v4f32") || !strcmp(name,"air.simd_broadcast.s.i16"))) {
                res = nir_read_invocation(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && a && r && op->count == 2 && (!strcmp(name,"air.simd_shuffle_up.u.i16") || !strcmp(name,"air.simd_shuffle_up.u.i8") || !strcmp(name,"air.simd_shuffle_up.f32") || !strcmp(name,"air.simd_shuffle_up.u.i32") || !strcmp(name,"air.simd_shuffle_up.s.i16"))) {
                res = nir_shuffle_up(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && a && op->count == 1 && !strcmp(name,"air.is_uniform.i64")) {
                res = nir_iand(b,nir_vote_ieq(b,1,nir_unpack_64_2x32_split_x(b,a)),
                                 nir_vote_ieq(b,1,nir_unpack_64_2x32_split_y(b,a)));
                break;
            }
            if (cs && a && op->count == 1 && (!strcmp(name,"air.simd_prefix_exclusive_sum.f32") || !strcmp(name,"air.simd_prefix_exclusive_sum.v4f32"))) {
                res = nir_exclusive_scan(b,a,.reduction_op=nir_op_fadd);
                break;
            }
            if (cs && a && r && op->count == 2 && (!strcmp(name,"air.quad_broadcast.u.i32") || !strcmp(name,"air.quad_broadcast.v4f32") || !strcmp(name,"air.quad_broadcast.f32") || !strcmp(name,"air.quad_broadcast.v3f32"))) {
                res = nir_quad_broadcast(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && a && op->count == 1 &&
                (!strcmp(name,"air.is_uniform.v2i16") || !strcmp(name,"air.is_uniform.v2i32") ||
                 !strcmp(name,"air.is_uniform.v4i16"))) {
                res = nir_vote_ieq(b,1,nir_u2u32(b,nir_channel(b,a,0)));
                for (unsigned j=1;j<a->num_components;j++)
                    res = nir_iand(b,res,nir_vote_ieq(b,1,nir_u2u32(b,nir_channel(b,a,j))));
                break;
            }
            if (cs && a && op->count == 1 && a->num_components == 1 &&
                (!strcmp(name,"air.is_uniform.i16") || !strcmp(name,"air.is_uniform.i32") ||
                 !strcmp(name,"air.is_uniform.i1") || !strcmp(name,"air.is_uniform.i8"))) {
                res = nir_vote_ieq(b,1,a->bit_size == 1 ? nir_b2i32(b,a) : nir_u2u32(b,a));
                break;
            }
            if (cs && !strcmp(name,"air.get_simdgroup_size.i32") && !op->count) {
                if (tensors) b->shader->info.min_subgroup_size=b->shader->info.max_subgroup_size=32;
                res = tensors ? nir_imm_int(b,32) : nir_load_subgroup_size(b);
                break;
            }
            if (cs && !strcmp(name,"air.get_simdgroup_size.i16") && !op->count) {
                res = nir_u2u16(b,nir_load_subgroup_size(b));
                break;
            }
            if (cs && op->count == 2 && a && r &&
                (!strcmp(name,"air.quad_shuffle_xor.v2f32") || !strcmp(name,"air.quad_shuffle_xor.v4f16"))) {
                res = nir_shuffle_xor(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && op->count == 2 && a && r && (!strcmp(name,"air.simd_shuffle_down.s.i32") || !strcmp(name,"air.simd_shuffle_down.u.i16") || !strcmp(name,"air.simd_shuffle_down.u.v4i16") || !strcmp(name,"air.simd_shuffle_down.u.i32") || !strcmp(name,"air.simd_shuffle_down.v4f32") || !strcmp(name,"air.simd_shuffle_down.f32") || !strcmp(name,"air.simd_shuffle_down.v2f32"))) {
                res = nir_shuffle_down(b,a,nir_u2u32(b,r));
                break;
            }
            if (cs && op->count == 4 && a && r && z && (!strcmp(name,"air.simd_shuffle_and_fill_down.v4f16") || !strcmp(name,"air.simd_shuffle_and_fill_down.f32"))) {
                nir_def *size = v[op->ids[3]];
                if (!size) return NULL;
                size = nir_u2u32(b,size);
                nir_def *lane = nir_iadd(b,nir_load_subgroup_invocation(b),nir_u2u32(b,z));
                nir_def *index = nir_umod(b,lane,size);
                res = nir_bcsel(b,nir_ult(b,lane,size),nir_shuffle(b,a,index),nir_shuffle(b,r,index));
                break;
            }
            if (cs && op->count == 2 && !strcmp(name,"air.simdgroup.barrier") &&
                m->values[op->op0].is_const && m->values[op->op1].is_const &&
                (m->values[op->op0].const_i64 == 1 || m->values[op->op0].const_i64 == 2) &&
                m->values[op->op1].const_i64 == 4) {
                nir_barrier(b,.execution_scope=SCOPE_SUBGROUP,.memory_scope=SCOPE_SUBGROUP,
                            .memory_semantics=NIR_MEMORY_ACQ_REL,
                            .memory_modes=m->values[op->op0].const_i64 == 1 ? nir_var_mem_global : nir_var_mem_shared);
                continue;
            }
            if (cs && ((op->count == 4 && !strcmp(name,"air.load.implicit_imageblock.v4f16")) ||
                       (op->count == 5 && !strcmp(name,"air.store.implicit_imageblock.v4f16")))) {
                unsigned store = op->count == 5;
                nir_def *xy = store ? z : r;
                if (!xy || xy->num_components != 2) return NULL;
                for (unsigned j=store; j<op->count; j++) {
                    const nm_bc_value_t *c = m->values+op->ids[j];
                    if (j != store+1 && (!c->is_const || c->const_i64)) return NULL;
                }
                nir_def *origin = nir_imul_imm(b,nir_trim_vector(b,nir_load_workgroup_id(b),2),32);
                nir_def *coord = nir_pad_vector(b,nir_iadd(b,origin,nir_u2u32(b,xy)),4);
                nir_def *image = nir_imm_int(b,241), *zero = nir_imm_int(b,0);
                if (store) {
                    if (!a || a->num_components != 4) return NULL;
                    nir_image_store(b,image,coord,zero,nir_f2f32(b,a),zero,
                        .image_dim=GLSL_SAMPLER_DIM_2D,.src_type=nir_type_float32);
                    continue;
                }
                res = nir_f2f16(b,nir_image_load(b,4,32,image,coord,zero,zero,
                    .image_dim=GLSL_SAMPLER_DIM_2D,.dest_type=nir_type_float32));
                break;
            }
            if (cs && op->count == 3 && !strcmp(name,"air.imageblock_data") && a &&
                a->num_components == 2 && m->values[op->op1].is_const && !m->values[op->op1].const_i64 &&
                m->values[op->op2].is_const && !m->values[op->op2].const_i64) {
                unsigned end=32768+1024*tile_stride;
                if (b->shader->info.shared_size>end) return NULL;
                b->shader->info.shared_size=end;
                nir_def *xy = nir_u2u32(b,a);
                nir_def *index = nir_iadd(b,nir_channel(b,xy,0),nir_imul_imm(b,nir_channel(b,xy,1),32));
                res = nir_u2u64(b,nir_iadd_imm(b,nir_imul_imm(b,index,tile_stride),32768));
                mem[op->dst_val].shared = true;
                break;
            }
            if (cs && op->count == 9 && (!strcmp(name,"air.write_imageblock_slice_to_texture_2d.i16.v4f16") ||
                !strcmp(name,"air.write_imageblock_slice_to_texture_2d.i16.v4f32") ||
                !strcmp(name,"air.write_imageblock_slice_to_texture_2d.i16.f32")) &&
                textures[op->op0] && r && mem[op->op1].shared) {
                nir_def *extent = v[op->ids[4]], *dest = v[op->ids[5]], *lod = v[op->ids[6]];
                const nm_bc_value_t *slice = m->values+op->ids[3];
                if (!extent || !dest || !lod || extent->num_components != 2 || dest->num_components != 2 ||
                    !m->values[op->ids[2]].is_const || !z || z->bit_size!=1 || z->num_components!=1 ||
                    !slice->is_const || slice->lanes[0] || slice->lanes[1] ||
                    !m->values[op->ids[7]].is_const || m->values[op->ids[7]].const_i64 ||
                    !m->values[op->ids[8]].is_const || m->values[op->ids[8]].const_i64 != 2) return NULL;
                nir_def *xy = nir_trim_vector(b,nir_load_local_invocation_id(b),2);
                // The slice's size-valid flag is independent of its format.
                // An absent extent is undef. A present one clips both axes.
                nir_block *join=NULL;
                if (m->values[op->ids[2]].const_i64) {
                    nir_def *inside=nir_ult(b,xy,nir_u2u32(b,extent));
                    nir_block *write=append_block(b);
                    join=append_block(b);
                    nir_goto_if(b,write,nir_iand(b,nir_channel(b,inside,0),nir_channel(b,inside,1)),join);
                    b->cursor=nir_after_block(write);
                }
                nir_def *index = nir_iadd(b,nir_channel(b,xy,0),nir_imul_imm(b,nir_channel(b,xy,1),32));
                nir_def *off = nir_iadd(b,nir_u2u32(b,r),nir_imul_imm(b,index,tile_stride));
                unsigned bits=tile_stride==8 ? 16 : 32;
                nir_def *rgba=nir_load_shared(b,tile_stride==4 ? 1 : 4,bits,off,.align_mul=bits/8);
                if (tile_stride==4) rgba=nir_pad_vector(b,rgba,4);
                nir_image_store(b,nir_imm_int(b,textures[op->op0]),
                    nir_pad_vector(b,nir_iadd(b,xy,nir_u2u32(b,dest)),4),nir_imm_int(b,0),
                    nir_f2f32(b,rgba),nir_u2u32(b,lod),.image_dim=GLSL_SAMPLER_DIM_2D,.src_type=nir_type_float32);
                if (join) {
                    nir_goto(b,join);
                    b->cursor=nir_after_block(join);
                }
                continue;
            }
            if (cs && op->count == 2 && !strcmp(name,"air.wg.barrier")) {
                if (!m->values[op->op0].is_const || (m->values[op->op0].const_i64 != 0 &&
                    m->values[op->op0].const_i64 != 1 && m->values[op->op0].const_i64 != 2 &&
                    m->values[op->op0].const_i64 != 3 && m->values[op->op0].const_i64 != 8) ||
                    !m->values[op->op1].is_const || m->values[op->op1].const_i64 != 1) return NULL;
                nir_barrier(b,.execution_scope=SCOPE_WORKGROUP,.memory_scope=SCOPE_WORKGROUP,
                            .memory_semantics=NIR_MEMORY_ACQ_REL,.memory_modes=nir_var_mem_shared |
                                (m->values[op->op0].const_i64 & 1 ? nir_var_mem_global : 0));
                continue;
            }
            if (cs && a && op->count == 1 && (!strcmp(name,"air.simd_sum.f32") || !strcmp(name,"air.simd_sum.v4f32") || !strcmp(name,"air.simd_sum.v3f32") || !strcmp(name,"air.simd_sum.v2f32"))) {
                res = nir_reduce(b,a,.reduction_op=nir_op_fadd);
                break;
            }
            if (standalone && op->count == 5 && a && a->bit_size == 64 && a->num_components == 1 &&
                (!strcmp(name,"air.write_texture_2d.i16.s.v4i16") || !strcmp(name,"air.write_texture_2d.i16.s.v4i32") || !strcmp(name,"air.write_texture_2d.s.v4i32") || !strcmp(name,"air.write_texture_2d.u.v4i32") || !strcmp(name,"air.write_texture_2d.i16.u.v4i32") ||
                 !strcmp(name,"air.write_texture_2d.i16.u.v4i16") || !strcmp(name,"air.write_texture_2d.v4f16") || !strcmp(name,"air.write_texture_2d.v4f32") ||
                 !strcmp(name,"air.write_texture_2d.i16.v4f16") || !strcmp(name,"air.write_texture_2d.i16.v4f32"))) {
                const nm_bc_value_t *lod = m->values+op->ids[3], *flags = m->values+op->ids[4];
                if (!r || !z || r->num_components != 2 || z->num_components != 4 ||
                    !lod->is_const || lod->const_i64 || !flags->is_const || (flags->const_i64 != 2 && flags->const_i64 != 3)) return NULL;
                nir_image_store(b,nir_u2u32(b,a),nir_pad_vector(b,nir_u2u32(b,r),4),
                    nir_imm_int(b,0),strstr(name,".s.") ? nir_i2i32(b,z) : strstr(name,".u.") ? nir_u2u32(b,z) : nir_f2f32(b,z),nir_imm_int(b,0),
                    .image_dim=GLSL_SAMPLER_DIM_2D,.src_type=strstr(name,".s.") ? nir_type_int32 : strstr(name,".u.") ? nir_type_uint32 : nir_type_float32);
                state->wrote_image = true;
                continue;
            }
            if (!vs && !op->count && !strcmp(name,"air.discard_fragment")) {
                nir_demote(b);
                continue;
            }
            if (!op->count && !strcmp(name,"air.get_read_sampler")) {
                samplers[op->dst_val] = UINT32_MAX;
                continue;
            }
            if (cs && a && op->count == 1 && (!strcmp(name,"air.is_null_texture_2d") ||
                !strcmp(name,"air.is_null_texture_2d_array"))) {
                // Optional resources use a null surface with zero extent.
                nir_def *extent = nir_build_tex(b,nir_texop_txs,.texture_offset=nir_u2u32(b,a),.is_array=strstr(name,"_array") != NULL,
                    .dim=GLSL_SAMPLER_DIM_2D,.lod=nir_imm_int(b,0));
                res = nir_ieq_imm(b,nir_channel(b,extent,0),0);
                break;
            }
            // AGX scheduling hint in a polling loop. Keep memory operations
            // ordered on Xe. No promise of inter-workgroup forward progress.
            if (cs && root->strided_callbacks && !strcmp(name,"llvm.agx3.yield") &&
                op->count==1 && !op->dst_val && a && a->bit_size==16 && a->num_components==1) {
                nir_barrier(b,.execution_scope=SCOPE_NONE,.memory_scope=SCOPE_DEVICE,
                    .memory_semantics=NIR_MEMORY_ACQ_REL,.memory_modes=nir_var_mem_global);
                continue;
            }
            if (cs && op->count == 7 && !strcmp(name,"air.atomic.global.cmpxchg.weak.i32")) {
                // AIR expected is an in/out private int*. A strong CAS is a
                // legal implementation of weak CAS. Only relaxed device scope.
                nir_variable *expected = mem[op->op1].temp;
                if (!expected || !a || !r || !z || mem[op->op0].shared || mem[op->op0].temp ||
                    a->bit_size!=64 || r->bit_size!=64 || z->bit_size!=32 ||
                    a->num_components!=1 || r->num_components!=1 || z->num_components!=1 ||
                    dst->kind!=NM_TY_INT || dst->bits!=32) return NULL;
                for (unsigned j=3; j<=5; j++) {
                    const nm_bc_value_t *arg = m->values+op->ids[j];
                    if (!arg->is_const || arg->const_i64!=(j==5 ? 2 : 0)) return NULL;
                }
                nir_def *idx = nir_ushr_imm(b,nir_u2u32(b,r),2);
                nir_def *compare = nir_load_array_var(b,expected,idx);
                nir_def *old = nir_global_atomic_swap(b,32,a,compare,z,.atomic_op=nir_atomic_op_cmpxchg);
                nir_store_array_var(b,expected,idx,old,1);
                res = old; // AIR compares the returned old word with expected.
                break;
            }
            if (cs && op->count==1 && !op->dst_val && textures[op->op0] &&
                !strcmp(name,"air.fence_texture_2d")) {
                nir_barrier(b,.execution_scope=SCOPE_NONE,.memory_scope=SCOPE_DEVICE,
                    .memory_semantics=NIR_MEMORY_ACQ_REL,.memory_modes=nir_var_image);
                continue;
            }
            if (cs && op->count == 3 && !strcmp(name,"air.atomic.fence") &&
                m->values[op->op0].is_const && m->values[op->op0].const_i64==1 &&
                m->values[op->op1].is_const && m->values[op->op1].const_i64==5 &&
                m->values[op->op2].is_const && m->values[op->op2].const_i64==2) {
                nir_barrier(b,.execution_scope=SCOPE_NONE,.memory_scope=SCOPE_DEVICE,
                    .memory_semantics=NIR_MEMORY_ACQ_REL,.memory_modes=nir_var_mem_global);
                continue;
            }
            if (cs && op->count >= 4 && a && !strncmp(name,"air.atomic.",11)) {
                bool local_mem = !strncmp(name+11,"local.",6);
                if (!local_mem && strncmp(name+11,"global.",7)) return NULL;
                const char *operation = name + (local_mem ? 17 : 18);
                bool load = !strcmp(operation,"load.i32");
                unsigned k = load ? 1 : 2;
                if (op->count != k+3 || mem[op->op0].shared != local_mem ||
                    !m->values[op->ids[k]].is_const || m->values[op->ids[k]].const_i64 ||
                    !m->values[op->ids[k+1]].is_const ||
                    m->values[op->ids[k+1]].const_i64 != (local_mem ? 1 : 2)) return NULL;
                nir_atomic_op atomic;
                if (load || !strcmp(operation,"add.u.i32") || !strcmp(operation,"add.s.i32")) atomic = nir_atomic_op_iadd;
                else if (!local_mem && (!strcmp(operation,"add.f32") || !strcmp(operation,"sub.f32")))
                    atomic = nir_atomic_op_fadd;
                else if (!strcmp(operation,"or.u.i32")) atomic = nir_atomic_op_ior;
                else if (!strcmp(operation,"store.i32")) atomic = nir_atomic_op_xchg;
                else if (!strcmp(operation,"min.u.i32")) atomic = nir_atomic_op_umin;
                else if (!strcmp(operation,"max.u.i32")) atomic = nir_atomic_op_umax;
                else if (!strcmp(operation,"min.s.i32")) atomic = nir_atomic_op_imin;
                else if (!strcmp(operation,"max.s.i32")) atomic = nir_atomic_op_imax;
                else return NULL;
                // Relaxed atomic load uses an atomic add of zero. The store
                // uses exchange so it cannot tear against another atomic RMW.
                if (load) r = nir_imm_int(b,0);
                if (!r || r->bit_size != 32 || r->num_components != 1) return NULL;
                if (!strcmp(operation,"sub.f32")) r = nir_fneg(b,r);
                res = local_mem ? nir_shared_atomic(b,32,nir_u2u32(b,a),r,.atomic_op=atomic) :
                                  nir_global_atomic(b,32,a,r,.atomic_op=atomic);
                if (!op->dst_val) continue;
                break;
            }
            unsigned binding = textures[op->op0];
            nir_def *dynamic = !binding && a && a->bit_size == 64 && a->num_components == 1 &&
                strstr(name,"texture_") ? nir_u2u32(b,a) : NULL;
            bool cube_write = !strcmp(name,"air.write_texture_cube.v4f32");
            if (cs && binding && r && z && op->count==5u+cube_write &&
                (cube_write || !strcmp(name,"air.write_texture_3d.v4f32"))) {
                nir_def *color=v[op->ids[2+cube_write]], *lod=v[op->ids[3+cube_write]];
                if (!color || !lod || r->num_components!=(cube_write ? 2 : 3) || color->num_components!=4) return NULL;
                nir_def *xyz=cube_write ? nir_vec3(b,nir_channel(b,r,0),nir_channel(b,r,1),z) : r;
                nir_def *zero=nir_imm_int(b,0);
                nir_image_store(b,nir_imm_int(b,binding),nir_pad_vector(b,xyz,4),zero,color,lod,
                    .image_dim=cube_write ? GLSL_SAMPLER_DIM_2D : GLSL_SAMPLER_DIM_3D,
                    .image_array=cube_write,.src_type=nir_type_float32);
                continue;
            }
            bool cube_read = !strcmp(name,"air.read_texture_cube.v4f32");
            if (!vs && binding && op->count==6 && z &&
                (cube_read || !strcmp(name,"air.read_texture_3d.v4f32"))) {
                nir_def *extra=v[op->ids[3]], *lod=v[op->ids[4]];
                if (!extra || !lod || z->num_components!=(cube_read ? 2 : 3) ||
                    extra->num_components!=(cube_read ? 1 : 3)) return NULL;
                // Cube integer fetches use a second 2D-array view of the same six faces.
                if (cube_read && !root->pointer_table && (standalone || binding!=1 || program->dual_texture)) return NULL;
                nir_def *xyz=cube_read ? nir_vec3(b,nir_channel(b,z,0),nir_channel(b,z,1),extra) : nir_iadd(b,z,extra);
                agg[op->dst_val].field[0]=nir_build_tex(b,nir_texop_txf,.texture_index=binding+(cube_read && !root->pointer_table),
                    .dim=cube_read ? GLSL_SAMPLER_DIM_2D : GLSL_SAMPLER_DIM_3D,.is_array=cube_read,
                    .coord=xyz,.lod=lod,.dest_type=nir_type_float32);
                program->sampled=true;
                continue;
            }
            if (!vs && !strcmp(name,"air.sample_texture_cube.v4f32")) {
                if (op->count!=7 || !binding || !samplers[op->op1] || samplers[op->op1]>16 ||
                    !z || z->num_components!=3) return NULL;
                for (unsigned j=3;j<7;j++) {
                    const nm_bc_value_t *c=m->values+op->ids[j];
                    if (!c->is_const || c->const_i64) return NULL;
                }
                agg[op->dst_val].field[0]=nir_build_tex(b,nir_texop_tex,.texture_index=binding,
                    .sampler_index=samplers[op->op1]-1,.dim=GLSL_SAMPLER_DIM_CUBE,
                    .coord=z,.dest_type=nir_type_float32);
                program->sampled=true;
                continue;
            }
            bool gather_array = !strcmp(name,"air.gather_texture_2d_array.v4f16") ||
                !strcmp(name,"air.gather_texture_2d_array.v4f32") ||
                !strcmp(name,"air.gather_texture_2d_array.s.v4i32") || !strcmp(name,"air.gather_texture_2d_array.u.v4i32");
            if (cs && (binding || dynamic) && op->count == 7u+gather_array && z && r && r->bit_size == 64 &&
                r->num_components == 1 && samplers[op->op1] <= 16 &&
                (gather_array || !strcmp(name,"air.gather_texture_2d.v4f16") || !strcmp(name,"air.gather_texture_2d.v4f32") ||
                 !strcmp(name,"air.gather_texture_2d.s.v4i32") || !strcmp(name,"air.gather_texture_2d.u.v4i32"))) {
                const nm_bc_value_t *component = m->values+op->ids[5+gather_array];
                nir_def *offset = v[op->ids[4+gather_array]];
                if (gather_array) {
                    nir_def *layer = v[op->ids[3]];
                    if (!layer || z->num_components != 2) return NULL;
                    z = nir_vec3(b,nir_channel(b,z,0),nir_channel(b,z,1),nir_u2f32(b,layer));
                }
                if (!component->is_const || (uint64_t)component->const_i64 > 3 || !offset ||
                    m->values[op->ids[3+gather_array]].const_i64 != -1 || m->values[op->ids[6+gather_array]].const_i64) return NULL;
                nir_def *g = nir_build_tex(b,nir_texop_tg4,.texture_index=binding,.texture_offset=dynamic,
                    .sampler_offset=nir_u2u32(b,r),.dim=GLSL_SAMPLER_DIM_2D,.coord=z,.is_array=gather_array,
                    .dest_type=strstr(name,".u.") ? nir_type_uint32 : strstr(name,".s.") ? nir_type_int32 : nir_type_float32);
                nir_def_as_tex(g)->component = component->const_i64;
                nir_tex_instr_add_src(nir_def_as_tex(g),nir_tex_src_offset,offset);
                agg[op->dst_val].field[0] = strstr(name,"f16") ? nir_f2f16(b,g) : g;
                continue;
            }
            if (cs && (binding || dynamic) && (op->count == 1 || op->count == 2) &&
                (!strcmp(name,"air.get_width_texture_2d_array") || !strcmp(name,"air.get_height_texture_2d_array") ||
                 !strcmp(name,"air.get_array_size_texture_2d_array"))) {
                nir_def *size = nir_build_tex(b,nir_texop_txs,.texture_index=binding,.texture_offset=dynamic,.is_array=true,
                    .dim=GLSL_SAMPLER_DIM_2D,.lod=op->count == 2 && r ? nir_u2u32(b,r) : nir_imm_int(b,0));
                res = nir_channel(b,size,strstr(name,"width") ? 0 : strstr(name,"height") ? 1 : 2);
                break;
            }
            if (cs && (binding || dynamic) && op->count == 7 && z && samplers[op->op1] == UINT32_MAX &&
                (!strcmp(name,"air.read_texture_2d_array.i16.v4f16") || !strcmp(name,"air.read_texture_2d_array.i16.v4f32") || !strcmp(name,"air.read_texture_2d_array.v4f32"))) {
                nir_def *layer = v[op->ids[3]], *offset = v[op->ids[4]], *lod = v[op->ids[5]];
                if (!layer || !offset || !lod) return NULL;
                nir_def *xy = nir_iadd(b,nir_u2u32(b,z),nir_i2i32(b,offset));
                nir_def *read = nir_build_tex(b,nir_texop_txf,.texture_index=binding,.texture_offset=dynamic,
                    .dim=GLSL_SAMPLER_DIM_2D,.is_array=true,.lod=nir_u2u32(b,lod),
                    .coord=nir_vec3(b,nir_channel(b,xy,0),nir_channel(b,xy,1),nir_u2u32(b,layer)),
                    .dest_type=nir_type_float32);
                agg[op->dst_val].field[0] = strstr(name,"f16") ? nir_f2f16(b,read) : read;
                continue;
            }
            if (cs && (binding || dynamic) && op->count == 6 && r && z &&
                (!strcmp(name,"air.write_texture_2d_array.i16.u.v4i16") || !strcmp(name,"air.write_texture_2d_array.i16.s.v4i32") || !strcmp(name,"air.write_texture_2d_array.s.v4i32") || !strcmp(name,"air.write_texture_2d_array.u.v4i32") || !strcmp(name,"air.write_texture_2d_array.i16.u.v4i32") ||
                 !strcmp(name,"air.write_texture_2d_array.i16.v4f16") || !strcmp(name,"air.write_texture_2d_array.v4f16") ||
                 !strcmp(name,"air.write_texture_2d_array.i16.v4f32") || !strcmp(name,"air.write_texture_2d_array.v4f32"))) {
                nir_def *rgba = v[op->ids[3]], *lod = v[op->ids[4]];
                if (!rgba || !lod || r->num_components != 2) return NULL;
                if (strstr(name,".u.v4i16")) rgba=nir_u2u32(b,rgba);
                nir_def *xy = nir_u2u32(b,r);
                nir_image_store(b,nir_u2u32(b,a),
                    nir_vec4(b,nir_channel(b,xy,0),nir_channel(b,xy,1),nir_u2u32(b,z),nir_imm_int(b,0)),
                    nir_imm_int(b,0),(strstr(name,".u.") || strstr(name,".s.")) ? rgba : nir_f2f32(b,rgba),nir_u2u32(b,lod),.image_dim=GLSL_SAMPLER_DIM_2D,
                    .image_array=true,.src_type=strstr(name,".s.") ? nir_type_int32 : strstr(name,".u.") ? nir_type_uint32 : nir_type_float32);
                continue;
            }
            if (standalone && op->count == 2 && (binding || dynamic) && r &&
                (!strcmp(name,"air.get_width_texture_2d") || !strcmp(name,"air.get_height_texture_2d"))) {
                nir_def *size = nir_build_tex(b,nir_texop_txs,.texture_index=binding,.texture_offset=dynamic,
                                              .dim=GLSL_SAMPLER_DIM_2D,.lod=nir_u2u32(b,r));
                res = nir_channel(b,size,!strcmp(name,"air.get_height_texture_2d"));
                break;
            }
            if (op->count == 5 && binding && samplers[op->op1] == UINT32_MAX &&
                !strcmp(name,"air.read_texture_2d_ms.v4f32")) {
                const nm_bc_value_t *sample = &m->values[op->ids[3]], *flags = &m->values[op->ids[4]];
                if (!z || z->num_components != 2 || z->bit_size != 32 ||
                    !sample->is_const || (uint64_t)sample->const_i64 >= 4 ||
                    !flags->is_const || flags->const_i64 != 1) return NULL;
                program->sampled = true;
                agg[op->dst_val].field[0] = nir_txf_ms(b,z,nir_imm_int(b,sample->const_i64),
                    .texture_index=binding,.dim=GLSL_SAMPLER_DIM_MS,.dest_type=nir_type_float32);
                continue;
            }
            if (op->count == 6 && (binding || dynamic) && samplers[op->op1] == UINT32_MAX &&
                (!strcmp(name,"air.read_texture_2d.i16.v4f32") || !strcmp(name,"air.read_texture_2d.i16.v4f16") ||
                 !strcmp(name,"air.read_texture_2d.i16.s.v4i16") || !strcmp(name,"air.read_texture_2d.i16.s.v4i32") || !strcmp(name,"air.read_texture_2d.i16.u.v4i32") || !strcmp(name,"air.read_texture_2d.i16.u.v4i16") ||
                 !strcmp(name,"air.read_texture_2d.v4f32") || !strcmp(name,"air.read_texture_2d.v4f16") ||
                 !strcmp(name,"air.read_texture_2d.u.v4i32"))) {
                nir_def *offset = v[op->ids[3]], *lod = v[op->ids[4]];
                const nm_bc_value_t *flags = &m->values[op->ids[5]];
                if (!z || z->num_components != 2 || !offset || offset->num_components != 2 ||
                    !lod || !flags->is_const || (flags->const_i64 && flags->const_i64 != 1 && flags->const_i64 != 3)) return NULL;
                if (!standalone) program->sampled = true;
                nir_def *read = nir_build_tex(b,nir_texop_txf,.texture_index=binding,.texture_offset=dynamic,
                    .dim=GLSL_SAMPLER_DIM_2D,.lod=nir_u2u32(b,lod),.coord=nir_iadd(b,nir_u2u32(b,z),nir_i2i32(b,offset)),
                    .dest_type=strstr(name,".u.") ? nir_type_uint32 : strstr(name,".s.") ? nir_type_int32 : nir_type_float32);
                agg[op->dst_val].field[0] = strstr(name,"f16") ? nir_f2f16(b,read) :
                    strstr(name,"v4i16") ? nir_u2u16(b,read) : read;
                continue;
            }
            if (!vs && !cs && !strcmp(name,"air.sample_compare_depth_2d.f32")) {
                unsigned slot=samplers[op->op1];
                if (op->count!=11 || !binding || !slot || slot>16 ||
                    !m->values[op->op2].is_const || m->values[op->op2].const_i64!=1) return NULL;
                nir_def *coord=v[op->ids[3]], *ref=v[op->ids[4]];
                if (!coord || coord->num_components!=2 || coord->bit_size!=32) return NULL;
                if (!ref || ref->bit_size!=32 || ref->num_components!=1) return NULL;
                // Normalized coordinates, implicit LOD, no bias or offset.
                for (unsigned j=5;j<11;j++) {
                    const nm_bc_value_t *c=m->values+op->ids[j];
                    if (!c->is_const || c->const_i64!=(j==5 ? -1 : 0) || c->lanes[0] || c->lanes[1])
                        return NULL;
                }
                agg[op->dst_val].field[0]=nir_build_tex(b,nir_texop_tex,.coord=coord,.comparator=ref,
                    .texture_index=binding,.sampler_index=slot-1,.dim=GLSL_SAMPLER_DIM_2D,
                    .dest_type=nir_type_float32);
                program->sampled=true;
                continue;
            }
            bool array2 = (!vs || m->pointer_table) && (!strcmp(name,"air.sample_texture_2d_array.v4f32") ||
                                 !strcmp(name,"air.sample_texture_2d_array.v4f16") ||
                                 !strcmp(name,"air.sample_texture_2d_array.s.v4i32") ||
                                 !strcmp(name,"air.sample_texture_2d_array.u.v4i16") ||
                                 !strcmp(name,"air.sample_texture_2d_array.u.v4i32"));
            bool array = standalone && !strcmp(name,"air.sample_texture_1d_array.v4f32");
            bool one = array || (standalone && !strcmp(name,"air.sample_texture_1d.v4f32"));
            bool three = (!vs || m->pointer_table) && (!strcmp(name,"air.sample_texture_3d.v4f16") ||
                                         !strcmp(name,"air.sample_texture_3d.v4f32"));
            if (!one && !three && !array2 && !(cs && (!strcmp(name,"air.sample_texture_2d.s.v4i16") || !strcmp(name,"air.sample_texture_2d.u.v4i32") || !strcmp(name,"air.sample_texture_2d.s.v4i32"))) && strcmp(name,"air.sample_texture_2d.v4f32") && strcmp(name,"air.sample_texture_2d.v4f16")) {
                res = math_call(b,name,op->count,a,r,z);
                break;
            }
            unsigned sampler = samplers[op->op1];
            nir_def *sampler_offset = !sampler && r && r->bit_size == 64 && r->num_components == 1 ?
                nir_u2u32(b,r) : NULL;
            if ((vs && !m->pointer_table) || op->count != 9u + array + array2 || (!binding && !dynamic) || !z || z->num_components != (one ? 1 : three ? 3 : 2) ||
                (!sampler && !sampler_offset) || sampler > 16) return NULL;
            const nm_bc_type_t *fn = m->types + m->values[op->subop].type_id;
            for (unsigned j = 0; j < op->count; j++) {
                if (m->values[op->ids[j]].type_id != m->func_params[fn->param_start+j]) return NULL;
                if (j < 3u + array + array2) continue;
                unsigned k = j - array2;
                const nm_bc_value_t *c = m->values + op->ids[j];
                if (standalone && !one && k == 4 && v[op->ids[j]] && v[op->ids[j]]->num_components == (three ? 3 : 2)) continue;
                if (!one && k == 5 && c->is_const && c->const_i64 == -1) continue;
                if (!one && k == 6 && (m->values[op->ids[5+array2]].const_i64 == -1 || ((standalone || program->dual_texture) && !cs && !vs)) && v[op->ids[6+array2]]) continue;
                if (!c->is_const || c->const_i64 != (k == 3 && !one ? -1 : 0) || c->lanes[0] || c->lanes[1])
                    return NULL;
            }
            if (array2) {
                nir_def *layer = v[op->ids[3]];
                if (!layer || layer->num_components != 1) return NULL;
                z = nir_vec3(b,nir_channel(b,z,0),nir_channel(b,z,1),nir_u2f32(b,layer));
            } else if (array) {
                if (!v[op->ids[3]]) return NULL;
                z = nir_vec2(b,z,nir_u2f32(b,v[op->ids[3]]));
            }
            nir_def *lod = one ? nir_imm_float(b,0) :
                m->values[op->ids[5+array2]].const_i64 == -1 ? v[op->ids[6+array2]] : NULL;
            const nm_bc_value_t *level = m->values+op->ids[6+array2];
            nir_def *bias = !lod && (!level->is_const || level->const_i64) ? v[op->ids[6+array2]] : NULL;
            if (vs && !lod) return NULL;
            nir_def *sample = nir_build_tex(b, lod ? nir_texop_txl : bias ? nir_texop_txb : nir_texop_tex, .coord = z,
                .lod = lod, .is_array = array || array2,
                .texture_index=binding,.texture_offset=dynamic, .sampler_index=sampler ? sampler-1 : 0, .sampler_offset=sampler_offset,
                .dim = one ? GLSL_SAMPLER_DIM_1D : three ? GLSL_SAMPLER_DIM_3D : GLSL_SAMPLER_DIM_2D, .dest_type = strstr(name,".u.") ? nir_type_uint32 : strstr(name,".s.") ? nir_type_int32 : nir_type_float32);
            // This Mesa builder counts bias without attaching its source.
            if (bias) nir_tex_instr_add_src(nir_def_as_tex(sample),nir_tex_src_bias,bias);
            const nm_bc_value_t *offset = &m->values[op->ids[4+array2]];
            if (!one && (!offset->is_const || offset->lanes[0] || offset->lanes[1] || (three && offset->lanes[2])))
                nir_tex_instr_add_src(nir_def_as_tex(sample),nir_tex_src_offset,v[op->ids[4+array2]]);
            agg[op->dst_val].field[0] = strstr(name,"f16") ? nir_f2f16(b,sample) :
                strstr(name,"v4i16") ? nir_u2u16(b,sample) : sample;
            program->sampled = true;
            continue;
        }
        case NM_OP_EXTRACT_VALUE:
            if (op->subop >= 17) return NULL;
            aggregate *src=&agg[op->op0];
            if (op->count) {
                if (op->count!=1 || !op->flags || op->flags>16 || op->ids[0]>=16 ||
                    !src->child || !src->child[op->subop] || !src->child[op->subop]->nested[op->flags-1]) return NULL;
                res=src->child[op->subop]->nested[op->flags-1][op->ids[0]];
                break;
            }
            if (!op->flags && src->child && src->child[op->subop]) {
                agg[op->dst_val]=*src->child[op->subop];
                continue;
            }
            if (op->flags > 16 || (op->flags && !src->nested[op->subop])) return NULL;
            if (!op->flags) {
                // Extracting a complete nested array preserves its fields for
                // a subsequent extractvalue in the helper's SSA namespace.
                if (dst->kind==NM_TY_ARRAY && dst->bits<=16 && agg[op->op0].nested[op->subop]) {
                    memcpy(agg[op->dst_val].field,agg[op->op0].nested[op->subop],
                           dst->bits*sizeof(nir_def *));
                    continue;
                }
                textures[op->dst_val] = agg[op->op0].texture[op->subop];
                samplers[op->dst_val] = agg[op->op0].sampler[op->subop];
            }
            res = op->flags ? agg[op->op0].nested[op->subop][op->flags-1] : agg[op->op0].field[op->subop];
            break;
        case NM_OP_UNREACHABLE:
            // AIR declares this CFG edge undefined. Terminate the invocation
            // without inventing a successor or a return value for a helper.
            nir_jump(b,nir_jump_halt);
            continue;
        case NM_OP_RET:
            if (return_block) return NULL;
            return_block = nir_cursor_current_block(b->cursor);
            returned = a;
            return_id = op->op0;
            continue;
        default: return NULL;
        }
        if (!res) return NULL;
        v[op->dst_val] = res;
    }
    if (!return_block) return NULL;
    b->cursor = nir_after_block(return_block);
    nir_def *a = returned;
    // Resolve backedges after all local definitions are available.
    for (unsigned k = 0, dest = 0; k < m->inst_count; k++) {
        const nm_bc_inst_t *in = &m->insts[k];
        if (in->kind == NM_OP_BR || in->kind == NM_OP_SWITCH || in->kind == NM_OP_UNREACHABLE || in->kind == NM_OP_RET) dest++;
        if (in->kind != NM_OP_PHI) continue;
        bool composite=agg[in->dst_val].chunks || m->types[in->dst_type].kind==NM_TY_STRUCT || m->types[in->dst_type].kind==NM_TY_ARRAY;
        aggregate *out=&agg[in->dst_val];
        for (unsigned field=0;field<(composite ? 17u : 1u);field++)
        for (unsigned part=0;part<=(out->nested[field] ? 16u : 0u);part++) {
            nir_def *def=!composite ? v[in->dst_val] :
                part ? out->nested[field][part-1] : out->field[field];
            if (!def) continue;
            nir_phi_instr *phi=nir_def_as_phi(def);
            for (unsigned j = 0; j < in->count; j += 2) {
                unsigned id = in->ids[j], from = in->ids[j+1];
                if (from >= n || dest >= n || id >= m->value_count) return NULL;
                if (part && !agg[id].nested[field]) return NULL;
                nir_def *incoming=!composite ? v[id] :
                    part ? agg[id].nested[field][part-1] : agg[id].field[field];
                if (!incoming || mem[id].temp != mem[in->dst_val].temp ||
                    mem[id].shared != mem[in->dst_val].shared ||
                    incoming->bit_size != phi->def.bit_size ||
                    incoming->num_components != phi->def.num_components) {
                    snprintf(program->error,sizeof(program->error),"#%u PHI incompatible storage or type",k);
                    return NULL;
                }
                nir_block *pred = edges[from] ? edges[from][dest] : exits[from];
                if (!pred) return NULL;
                bool duplicate = false;
                for (unsigned l=0; l<j; l+=2) if (in->ids[l+1] == from) {
                    if (in->ids[l] != id) return NULL;
                    duplicate = true;
                }
                if (!duplicate) nir_phi_instr_add_src(phi,pred,incoming);
            }
            nir_instr_insert(nir_before_block(blocks[dest]),&phi->instr);
        }
    }
    if (call) {
        if (!call->dst_val) a=nir_imm_true(b);
        else if (!a && (agg[return_id].field[0] || agg[return_id].child || agg[return_id].nested[0])) {
            caller->agg[call->dst_val] = agg[return_id];
            a=agg[return_id].field[0] ? agg[return_id].field[0] : nir_imm_true(b);
        }
        ralloc_free(scratch);
        return a;
    }
    if (cs || (!vs && !m->color_count && state->wrote_image)) return nir_imm_true(b);
    if (vs) {
        if (!a) a = agg[return_id].field[0];
        for (unsigned j = 0; j < m->varying_count; j++) {
            nir_def *field = agg[return_id].field[j+1];
            if (field && field->bit_size == 16) field = nir_f2f32(b,field);
            if (!field || field->num_components > 4)
                return NULL;
            nir_variable *out = nir_variable_create(b->shader, nir_var_shader_out,
                glsl_vec_type(field->num_components), m->outputs[j]);
            out->data.location = m->point_size_field == j+1 ? VARYING_SLOT_PSIZ : VARYING_SLOT_VAR0+j;
            nir_store_var(b, out, field, (1u << field->num_components) - 1);
        }
    }
    if (!vs && !a && m->color_count == 1) a = agg[return_id].field[0];
    if (!vs && m->color_count > 1) {
        if (m->color_count > 8) return NULL;
        a = agg[return_id].field[0];
        for (unsigned j = 1; j < m->color_count; j++) {
            nir_def *field = agg[return_id].field[j];
            if (field && field->bit_size == 16) field = nir_f2f32(b,field);
            if (!field || field->bit_size != 32 || field->num_components > 4) return NULL;
            nir_variable *rt = state->rt[m->color_slot[j]];
            if (!rt) rt = nir_variable_create(b->shader, nir_var_shader_out,
                glsl_vec_type(field->num_components), "color");
            if (glsl_get_vector_elements(rt->type) != field->num_components) return NULL;
            rt->data.location = FRAG_RESULT_DATA0 + m->color_slot[j];
            nir_store_var(b,rt,field,(1u << field->num_components)-1);
        }
    }
    if (!vs && standalone && a && a->num_components < 4)
        a = nir_pad_vector(b,a,4);
    if (a && a->bit_size == 16) a = nir_f2f32(b,a);
    return a && a->num_components == 4 ? a : NULL;
}

nir_shader *nm_lower_cs(const nm_air_module_t *m, const struct brw_compiler *compiler,
                         void *ctx, unsigned size, unsigned *buffers, char *err, size_t cap) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,
        &compiler->nir_options[MESA_SHADER_COMPUTE],"%s",m->kernel_name);
    ralloc_steal(ctx,b.shader);
    b.impl->structured = false;
    // Fold literal-only ALU chains as they are built, before structurization
    // and the first full traversal of a potentially large compute CFG.
    b.constant_fold_alu = true;
    unsigned height=m->workgroup_height ? m->workgroup_height : 1;
    unsigned depth=m->workgroup_depth ? m->workgroup_depth : 1;
    unsigned yz=height*depth;
    if (!size || size>1024 || size%yz || (m->max_work_group_size && size>m->max_work_group_size)) {
        if (err && cap) snprintf(err,cap,"invalid threadgroup shape");
        return NULL;
    }
    b.shader->info.workgroup_size[0] = size/yz;
    b.shader->info.workgroup_size[1] = height;
    b.shader->info.workgroup_size[2] = depth;
    if (m->guard_grid) {
        if (!m->pointer_table) return NULL;
        // Guard the whole AIR body before any application memory access.
        for (unsigned i=0;i<m->arg_count;i++) {
            switch (m->args[i].kind) {
            case NM_ARG_SIZE: case NM_ARG_LID: case NM_ARG_SGID: case NM_ARG_SGCOUNT:
            case NM_ARG_LANE: case NM_ARG_QUAD_ID: case NM_ARG_QUAD_LANE:
                if (err && cap) snprintf(err,cap,"partial group needs local execution geometry");
                return NULL;
            default: break;
            }
        }
        nir_def *extent=grid_extent(&b,m);
        nir_def *inside=nir_ult(&b,nir_load_global_invocation_id(&b,32),extent);
        nir_def *active=nir_iand(&b,nir_channel(&b,inside,0),
            nir_iand(&b,nir_channel(&b,inside,1),nir_channel(&b,inside,2)));
        nir_block *body=append_block(&b), *outside=append_block(&b);
        nir_goto_if(&b,body,active,outside);
        b.cursor=nir_after_block(outside);
        nir_jump(&b,nir_jump_return);
        b.cursor=nir_after_block(body);
    }
    inline_state state = {.remaining=m->strided_callbacks ? 400000 : 100000};
    state.global_sampler = rzalloc_array(ctx,unsigned,m->first_param_val_id);
    nm_render_program p = {.ctx=ctx};
    if (!state.global_sampler || !lower(&b,m,m,NULL,NULL,0,&state,NULL,&p)) {
        if (err && cap) snprintf(err,cap,"%s",p.error);
        return NULL;
    }
    *buffers = state.buffers;
    nir_jump(&b,nir_jump_return);
    nir_sort_unstructured_blocks(b.impl);
    nir_validate_shader(b.shader,"AIR compute CFG");
    nir_lower_goto_ifs(b.shader);
    // Structurization can introduce early returns at unreachable exits.
    // Resolve them before BRW divergence analysis requires a single exit.
    nir_lower_returns(b.shader);
    // Fold byte offsets before classifying indirect stack accesses. Expanding
    // a constant subscript into a branch tree needlessly multiplies the CFG.
    nir_opt_copy_prop(b.shader);
    nir_opt_constant_folding(b.shader);
    nir_opt_dead_cf(b.shader);
    nir_opt_dce(b.shader);
    nir_opt_cse(b.shader);
    // Structurization turns short AIR joins into diamonds. Collapse them
    // before indirect lowering can duplicate the control flow. Only clean
    // up again if the select or phi pass actually rewrote a definition.
    if (b.impl->ssa_alloc > 1500) {
        const nir_opt_peephole_select_options opts = {
            .limit = 8, .indirect_load_ok = true, .expensive_alu_ok = true,
        };
        bool changed = nir_opt_peephole_select(b.shader,&opts);
        changed |= nir_opt_remove_phis(b.shader);
        if (changed) {
            nir_opt_copy_prop(b.shader);
            nir_opt_constant_folding(b.shader);
            nir_opt_dead_cf(b.shader);
            nir_opt_dce(b.shader);
        }
    }
    // Promote directly addressed locals before assigning scratch offsets.
    // This can expose constant indices through a store/load pair. Drop
    // write-only temporaries while derefs still identify their owners.
    if (!exec_list_is_empty(&b.impl->locals)) {
        if (nir_lower_vars_to_ssa(b.shader)) {
            nir_opt_copy_prop(b.shader);
            nir_opt_constant_folding(b.shader);
            nir_opt_dce(b.shader);
        }
        nir_remove_dead_variables(b.shader,nir_var_function_temp,NULL);
    }
    // Preserve the small-array SSA path. Large, indirectly indexed private
    // arrays use per-invocation scratch, never device or threadgroup memory.
    nir_lower_vars_to_scratch(b.shader,32,glsl_get_natural_size_align_bytes,
                              glsl_get_natural_size_align_bytes);
    nir_lower_indirect_derefs_to_if_else_trees(b.shader,nir_var_function_temp,8);
    nir_validate_shader(b.shader,"AIR compute");
    return b.shader;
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
    b.impl->structured = false;
    inline_state state = {.remaining = 100000};
    state.global_sampler = rzalloc_array(p->ctx,unsigned,m->first_param_val_id);
    if (!state.global_sampler) return NULL;
    nir_variable *out = NULL;
    if (vs || m->color_count) {
        out = nir_variable_create(b.shader,nir_var_shader_out,glsl_vec4_type(),vs ? "position" : "color");
        out->data.location = vs ? VARYING_SLOT_POS : FRAG_RESULT_DATA0 + m->color_slot[0];
        state.rt[m->color_slot[0]] = out;
    }
    nir_def *result = lower(&b,m,m,NULL,NULL,0,&state,vertex,p);
    if (!result) return NULL;
    if (out) nir_store_var(&b,out,result,0xf);
    nir_jump(&b,nir_jump_return);
    nir_sort_unstructured_blocks(b.impl);
    nir_validate_shader(b.shader,"AIR inlined CFG");
    nir_lower_goto_ifs(b.shader);
    // Structurization can introduce early returns at unreachable exits.
    // Resolve them before BRW divergence analysis requires a single exit.
    nir_lower_returns(b.shader);
    // Metal position.xy is sampled at pixel centers. BRW lowers to integer pixel coordinates.
    if (!vs) {
        b.shader->info.fs.early_fragment_tests=m->early_fragment_tests;
        nir_lower_wpos_center(b.shader);
    }
    nir_validate_shader(b.shader, "AIR graphics");
    p->validated = true;
    snprintf(p->error, sizeof(p->error), "brw_compile");
    struct brw_nir_compiler_opts opts = {0};
    dump_nir(b.shader, "before.nir");
    brw_preprocess_nir(compiler, b.shader, &opts);
    dump_nir(b.shader, "after.nir");
    nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
    struct brw_vs_prog_key vk = {.max_payload_percent = 90};
    struct brw_fs_prog_key fk = {.multisample_fbo = p->multisample ? INTEL_ALWAYS : INTEL_NEVER};
    for (unsigned i = 0; i < m->color_count; i++)
        if (fk.nr_color_regions <= m->color_slot[i]) fk.nr_color_regions = m->color_slot[i]+1;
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
    dump_begin(&params);
    const unsigned *code = brw_compile(compiler, &params);
    dump_end(&params);
    dump_eu(p->dev, code, params.prog_data);
    if (code && !nm_copy_table_relocs(m->table_relocs,params.prog_data)) return NULL;
    if (!code) fprintf(stderr, "%s: %s\n", m->kernel_name, params.error_str ? params.error_str : "compile failed");
    return code;
}

bool nm_compile_render_with_fetch(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       bool vertex_fetch, nm_render_program *p) {
    return nm_compile_render_options(vs,fs,vertex_fetch,false,false,p);
}

bool nm_compile_render_options(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       bool vertex_fetch, bool multisample, bool dual_texture, nm_render_program *p) {
    *p = (nm_render_program){.multisample=multisample,.dual_texture=dual_texture};
    if (vs->stage != NM_AIR_STAGE_VERTEX || fs->stage != NM_AIR_STAGE_FRAGMENT) return false;
    if (!fs->color_count || fs->color_count > (fs->pointer_table ? 4u : 2u)) return false;
    for (unsigned i=0;i<fs->color_count;i++)
        if (fs->color_slot[i]!=i) return false;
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
    p->vertex_fetch = vertex_fetch;
    p->vs_code = compile_stage(compiler, vs, p, vs);
    if (!p->vs_code) goto fail;
    p->fs_code = compile_stage(compiler, fs, p, vs);
    if (!p->fs_code || (fs->color_count == 2 && p->sampled && !fs->pointer_table)) goto fail;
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
    fprintf(stderr,"stage compile: %s\n",p->error);
    nm_render_dispose(p);
    return false;
}

bool nm_compile_render(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       nm_render_program *program) {
    return nm_compile_render_with_fetch(vs,fs,false,program);
}

void nm_render_dispose(nm_render_program *p) {
    if (p->ctx) {
        ralloc_free(p->ctx);
        glsl_type_singleton_decref();
        *p = (nm_render_program){0};
    }
}


unsigned nm_compile_stage(const nm_air_module_t *m, bool *validated, char *error, size_t cap) {
    *validated = false;
    if (m->stage != NM_AIR_STAGE_VERTEX && m->stage != NM_AIR_STAGE_FRAGMENT) {
        snprintf(error,cap,"expected a graphics entry");
        return 0;
    }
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
