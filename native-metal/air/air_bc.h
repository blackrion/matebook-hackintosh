// SPDX-License-Identifier: MIT
#pragma once

#include "metallib.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NM_TY_VOID = 0,
    NM_TY_FLOAT,
    NM_TY_HALF,
    NM_TY_INT,
    NM_TY_PTR,
    NM_TY_FUNC,
    NM_TY_VECTOR,
    NM_TY_STRUCT,
    NM_TY_ARRAY, NM_TY_OTHER, NM_TY_METADATA, NM_TY_BFLOAT,
} nm_bc_type_kind_t;

typedef struct {
    nm_bc_type_kind_t kind;
    uint32_t bits;          // INT width (e.g. 32, 64) or VECTOR lanes
    uint32_t elem_type;     // PTR pointee, VECTOR elem, or FUNC return type
    uint32_t addr_space;    // PTR address space (1=device, 2=constant, 3=threadgroup)
    uint32_t param_start;   // STRUCT field or FUNC param type indices in module.func_params[]
    uint32_t param_count;
} nm_bc_type_t;

typedef enum {
    NM_ARG_UNKNOWN = 0, NM_ARG_LID, NM_ARG_SIZE, NM_ARG_GRID, NM_ARG_SGID, NM_ARG_SGCOUNT, NM_ARG_LANE, NM_ARG_ATTRIBUTE, NM_ARG_TARGET,
    NM_ARG_BUFFER,
    NM_ARG_THREAD_POSITION_IN_GRID,
    NM_ARG_THREADGROUP_POSITION_IN_GRID,
    NM_ARG_THREAD_POSITION_IN_THREADGROUP,
    NM_ARG_VERTEX_ID, NM_ARG_INSTANCE_ID,
    NM_ARG_POSITION, NM_ARG_POINT_COORD,
    NM_ARG_FUNCTION_TABLE, NM_ARG_QUAD_ID, NM_ARG_QUAD_LANE, NM_ARG_IMAGEBLOCK, NM_ARG_VARYING, NM_ARG_TEXTURE, NM_ARG_SAMPLER, NM_ARG_THREADS_GRID, NM_ARG_SIMD_WIDTH,
} nm_air_arg_kind_t;

typedef struct {
    nm_air_arg_kind_t kind;
    uint32_t param_index;   // LLVM function argument ordinal
    uint32_t buffer_index;  // [[buffer(N)]] location index
    uint32_t addr_space;
    char semantic[96];
    uint32_t location_global; // one-based SSA ID for a function-constant location
    bool array_ref;
    bool indirect_buffer;
    uint32_t buffer_size, buffer_align, field_count;
    struct { uint32_t offset, size, id; bool pointer; } fields[4];
    bool linear, flat;
    unsigned dimension;
    bool write_only, sampled;
    bool writable;          // air.read_write or air.write
    uint32_t type_id;       // LLVM type ID of parameter
} nm_air_arg_t;

typedef enum {
    NM_OP_CAST = 1,
    NM_OP_GEP,
    NM_OP_LOAD,
    NM_OP_STORE,
    NM_OP_BINOP,
    NM_OP_RET,
    NM_OP_INSERT_ELEMENT,
    NM_OP_EXTRACT_ELEMENT,
    NM_OP_SHUFFLE,
    NM_OP_INSERT_VALUE, NM_OP_EXTRACT_VALUE, NM_OP_CALL, NM_OP_CMP, NM_OP_SELECT, NM_OP_BR, NM_OP_PHI, NM_OP_NEG, NM_OP_ALLOCA, NM_OP_SWITCH, NM_OP_FREEZE, NM_OP_UNREACHABLE,
} nm_bc_op_kind_t;

typedef struct {
    nm_bc_op_kind_t kind;
    uint32_t dst_val;       // SSA value ID produced (0 for STORE/RET)
    uint32_t dst_type;      // Type ID of dst_val (or element type for GEP)
    uint32_t subop;         // LLVM BINOP/CAST opcode
    uint32_t op0;           // Value ID (base ptr / lhs / cast src)
    uint32_t op1;           // Value ID (index / rhs / store val)
    uint32_t op2;
    uint32_t count, ids[256]; // GEP indices, call arguments or PHI (value, block) pairs
    uint32_t flags;         // Fast-math flags, inbounds or encoded load/store alignment
} nm_bc_inst_t;

typedef struct {
    uint32_t name_offset, name_size;
    const char *name; // Owned by the root module, borrowed by helper SSA maps.
    uint32_t global_as;
    uint32_t initializer, cast_source; // one-based global initializer / bitcast source
    unsigned gep_base, gep_type, num_indices, indices[16];
    uint16_t body_index, helper_index; // One-based, on root function declarations only.
    bool is_const;
    uint32_t type_id;
    int64_t const_i64;
    uint32_t lanes[64]; // Raw bits, including FP32 constants
} nm_bc_value_t;

typedef enum {
    NM_FC_BOOL=1, NM_FC_I32, NM_FC_U32, NM_FC_F32, NM_FC_HALF, NM_FC_SHORT,
    NM_FC_USHORT, NM_FC_UCHAR, NM_FC_LONG, NM_FC_ULONG, NM_FC_INT4,
    NM_FC_FLOAT2, NM_FC_FLOAT4, NM_FC_SHORT2, NM_FC_USHORT2, NM_FC_UCHAR2, NM_FC_UCHAR4
} nm_fc_type;

static inline unsigned nm_fc_width(unsigned type) {
    switch (type) {
    case NM_FC_FLOAT4: case NM_FC_INT4: case NM_FC_UCHAR4: return 4;
    case NM_FC_FLOAT2: case NM_FC_SHORT2: case NM_FC_USHORT2: case NM_FC_UCHAR2: return 2;
    default: return 1;
    }
}
static inline unsigned nm_fc_bits(unsigned type) {
    switch (type) {
    case NM_FC_BOOL: case NM_FC_UCHAR: case NM_FC_UCHAR2: case NM_FC_UCHAR4: return 8;
    case NM_FC_HALF: case NM_FC_SHORT: case NM_FC_USHORT: case NM_FC_SHORT2: case NM_FC_USHORT2: return 16;
    case NM_FC_LONG: case NM_FC_ULONG: return 64;
    default: return 32;
    }
}
typedef struct {
    uint32_t index, type;
    uint64_t bits[4]; // raw bits per component, bool is 0 or 1
} nm_func_const_t;
typedef struct {
    const nm_func_const_t *entries; // strictly increasing Metal indices
    size_t count;
} nm_specialization;
typedef struct {
    uint32_t index, type, initializer;
} nm_fc_decl;

static inline bool nm_valid_specialization(const nm_specialization *s) {
    if (!s || s->count > 65536 || (s->count && !s->entries)) return false;
    for (size_t i=0; i<s->count; i++) {
        const nm_func_const_t *c = s->entries+i;
        if (c->index > UINT16_MAX || (i && c[-1].index >= c->index) ||
            c->type < NM_FC_BOOL || c->type > NM_FC_UCHAR4 ||
            (c->type == NM_FC_BOOL && c->bits[0] > 1)) return false;
        unsigned bits = nm_fc_bits(c->type);
        for (unsigned j=0; j<nm_fc_width(c->type); j++)
            if (bits<64 && (c->bits[j]>>bits)) return false;
    }
    return true;
}

typedef struct nm_air_module {
    nm_air_stage_t stage;
    uint64_t pointer_table; // optional linked GPU buffer-address table
    unsigned texture_base, max_work_group_size;
    // Dispatch specialization of a borrowed module. Zero defaults to 1D.
    // Width is inferred from the total thread count and these two extents.
    uint16_t workgroup_height, workgroup_depth;
    bool guard_grid; // partial threadgroups, exact bounds in the dispatch table
    bool early_fragment_tests;
    struct nm_table_relocs *table_relocs; // optional output borrowed during compilation
    char kernel_name[128];
    nm_bc_type_t *types;
    uint32_t type_count;
    uint32_t *func_params;
    uint32_t func_param_count;

    uint32_t kernel_fn_val_id;
    uint32_t kernel_fn_type_id;
    uint32_t kernel_param_count;
    uint32_t first_param_val_id; // SSA value ID of param 0 inside FUNCTION_BLOCK

    char outputs[16][96];
    unsigned point_size_field;
    unsigned color_slot[8];
    unsigned varying_count, color_count;
    nm_air_arg_t *args;
    uint32_t arg_count;

    nm_bc_value_t *values;       // Module-level values + function params + inst results
    uint32_t value_count;

    nm_bc_inst_t *insts;
    uint32_t inst_count;
    uint32_t block_count;
    // Entry owns the reachable bodies. Each borrows its type tables and
    // has an independent function-local SSA namespace.
    struct nm_air_module *helpers;
    unsigned helper_count;
    // Borrowed definitions. Zero count retains the single-target specialization.
    const struct nm_air_module *visible;
    unsigned visible_count;
    // Explicit corpus specialization for named prefix/postfix callbacks.
    bool strided_callbacks;
    // Borrowed post-initialization booleans, indexed by module-global SSA ID.
    // Zero means unspecified, 1/2 encode false/true.
    const uint8_t *bool_constants;
    struct nm_air_module *static_init; // borrowed from helpers
    unsigned static_init_count; // constructors occupy the first helper slots
    nm_fc_decl *constants;
    size_t constant_count;
    const nm_specialization *specialization; // borrowed, NULL for unspecialized corpus
} nm_air_module_t;

// Decode an unwrapped AIR LLVM bitcode buffer (starting with "BC\xC0\xDE") for `entry_name`
// (one entry per metallib slice). Zero libLLVM dependency.
bool nm_air_bc_decode(const uint8_t *bc, size_t len, const char *entry_name,
                      nm_air_module_t *out, char *err, size_t err_cap);
// Reflection only. Skip instruction bodies, including unsupported opcodes.
bool nm_air_bc_constants(const uint8_t *bc, size_t len, nm_air_module_t *out, char *err, size_t cap);
void nm_air_module_dispose(nm_air_module_t *mod);

#ifdef __cplusplus
}
#endif
