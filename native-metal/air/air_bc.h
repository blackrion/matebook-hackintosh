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
    bool linear;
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
    uint32_t flags;         // Fast-math flags or inbounds
} nm_bc_inst_t;

typedef struct {
    uint32_t name_offset, name_size;
    char name[512];
    uint32_t global_as;
    uint32_t initializer, cast_source; // one-based global initializer / bitcast source
    unsigned gep_base, gep_type, num_indices, indices[16];
    bool is_const;
    uint32_t type_id;
    int64_t const_i64;
    uint32_t lanes[64]; // Raw bits, including FP32 constants
} nm_bc_value_t;

typedef struct nm_air_module {
    nm_air_stage_t stage;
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
} nm_air_module_t;

// Decode an unwrapped AIR LLVM bitcode buffer (starting with "BC\xC0\xDE") for `entry_name`
// (one entry per metallib slice). Zero libLLVM dependency.
bool nm_air_bc_decode(const uint8_t *bc, size_t len, const char *entry_name,
                      nm_air_module_t *out, char *err, size_t err_cap);
void nm_air_module_dispose(nm_air_module_t *mod);

#ifdef __cplusplus
}
#endif
