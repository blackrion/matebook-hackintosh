// SPDX-License-Identifier: MIT
#pragma once
#include "../air/air_bc.h"

// Per-stage immutable AIR layout. Buffer addresses live in a GPU pointer
// table, not in BTIs. Entries are indexed by the original Metal location.
enum nm_dimension { NM_UNKNOWN, NM_2D, NM_ARRAY, NM_3D, NM_CUBE, NM_2D_MS };
enum nm_access { NM_NONE, NM_READ, NM_WRITE, NM_RW, NM_CONSTANT };
typedef struct {
    unsigned access, size, alignment;
} nm_buffer_info;
typedef struct {
    unsigned access, dimension, bti;
    bool sampled;
} nm_texture_info;
typedef struct {
    unsigned buffer, offset, stride, components;
    enum { NM_FLOAT, NM_UNORM8, NM_HALF, NM_INT4, NM_UINT4 } format;
} nm_vertex_layout;
typedef struct {
    nm_buffer_info buffers[31];
    nm_texture_info textures[16];
    unsigned sampler_mask, sampler_count, table_count;
    uint64_t pointer_table;
} nm_stage_layout;
typedef struct {
    nm_stage_layout stages[3];
    nm_vertex_layout attributes[16];
    unsigned attribute_mask, varying_count, linear_mask, flat_mask, colors;
    unsigned simd, local[3], slm, max_threads;
    bool compute, depth, stencil, early_fragment_tests, uses_discard;
} nm_pipeline_reflection;
