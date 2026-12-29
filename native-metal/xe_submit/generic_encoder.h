// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/reflection.h"
#include "../compiler/air_render.h"
#include "../compiler/air_to_intel.h"

typedef enum { NM_OK, NM_INVALID, NM_SLOT, NM_MISSING, NM_RANGE, NM_UNSUPPORTED,
               NM_COMPILE, NM_LAYOUT } nm_status;
#include "image_binding.h"
// Sorted live allocations. Map the returned ranges in the same private VM.
// Release only after the last GPU fence. The control pages precede all resources.
typedef struct {
    uint64_t base, end;
    nm_range *live;
    size_t count, capacity;
} nm_va;
nm_status nm_va_init(nm_va *, uint64_t base, uint64_t bytes);
nm_status nm_va_alloc(nm_va *, uint64_t bytes, uint64_t alignment, nm_range *);
nm_status nm_va_free(nm_va *, nm_range);
void nm_va_destroy(nm_va *);

typedef enum { NM_NEVER, NM_LESS, NM_EQUAL, NM_LEQUAL, NM_GREATER, NM_NOT_EQUAL,
               NM_GEQUAL, NM_ALWAYS } nm_compare;
typedef struct {
    enum nm_address { NM_CLAMP, NM_REPEAT, NM_MIRROR_REPEAT, NM_BORDER } x,y,z;
    nm_compare compare;
    float border[4];
} nm_sampler;
typedef struct {
    bool enable;
    enum nm_factor { NM_ZERO, NM_ONE, NM_SRC_ALPHA, NM_INV_SRC_ALPHA, NM_DST_ALPHA,
        NM_INV_DST_ALPHA, NM_SRC_COLOR, NM_INV_SRC_COLOR, NM_DST_COLOR, NM_INV_DST_COLOR } src,dst;
    enum { NM_ADD, NM_SUBTRACT, NM_REVERSE_SUBTRACT, NM_MIN, NM_MAX } op;
} nm_blend;
typedef struct {
    nm_range buffers[31];
    nm_image textures[16];
    enum { NM_UNBOUND, NM_NEAREST, NM_LINEAR } samplers[16];
    nm_sampler sampler_state[16];
} nm_resources;
typedef struct {
    unsigned x,y,width,height;
} nm_rect;
typedef struct {
    nm_resources stages[3];
    nm_image color_attachments[4];
    nm_range depth, stencil;
    uint8_t stencil_reference;
    nm_rect viewport, scissor;
    unsigned vertices, groups[3], instances; // zero instances defaults to one
    enum { NM_DIRECT, NM_U16, NM_U32 } index_type;
    nm_range indices;
    // GPU arguments: group counts, or Metal draw arguments. Base instance zero.
    // Indexed indirect is limited to attribute fetch. Producer guarantees
    // firstIndex + count fits indices and index + baseVertex fits each stream.
    nm_range indirect;
    const nm_va *vm; // required, with the same base as the linked pipeline
    bool strip, blend;
    bool independent_blend;
    nm_blend targets[4];
    enum { NM_NO_CULL, NM_FRONT, NM_BACK } cull;
    bool ccw_front, wireframe, depth_clamp;
    float depth_bias, depth_slope, depth_bias_clamp;
    // Attachment formats belong to the PSO. Depth operations vary per draw.
    bool depth_test, depth_write;
    nm_compare depth_compare;
    uint32_t first_vertex; // direct non-indexed draws
    uint32_t grid_threads[3]; // exact dispatchThreads extent for guarded kernels
} nm_bindings;
typedef struct {
    uint64_t base;
    nm_pipeline_reflection reflection;
    nm_intel_cs_binary_t cs;
    nm_render_program graphics;
    struct nm_table_relocs table_relocs[3];
    bool relocatable, guard_grid;
} nm_pipeline;

// nm_link and nm_link_library use the prototype BASE. nm_link_at takes a custom VM.
// Modules are borrowed for compilation only. NULL fragment selects compute.
nm_status nm_link(nm_pipeline *, const nm_air_module_t *, const nm_air_module_t *,
                  const nm_vertex_layout attributes[16], bool depth, bool stencil, unsigned local_x);
nm_status nm_link_at(nm_pipeline *, const nm_air_module_t *, const nm_air_module_t *,
                     const nm_vertex_layout attributes[16], bool depth, bool stencil, unsigned local_x,
                     const nm_va *vm);
nm_status nm_link_msaa4(nm_pipeline *, const nm_air_module_t *, const nm_air_module_t *,
                        const nm_vertex_layout attributes[16], const nm_va *);
// Ordinals address the direct AIR64 slice. SIZE_MAX fragment selects compute.
nm_status nm_link_library(nm_pipeline *, const uint8_t *data, size_t length,
                          size_t first, size_t fragment, const nm_vertex_layout attributes[16],
                          bool depth, bool stencil, unsigned local_x);
// Compile once for a shader variant. Rebase only a shallow dispatch copy
// before nm_encode. The owner retains the ISA and BRW relocation records.
nm_status nm_link_relocatable(nm_pipeline *, const nm_air_module_t *, const nm_air_module_t *,
                              const nm_vertex_layout attributes[16], bool depth, bool stencil, unsigned local_x);
nm_status nm_rebase_dispatch(nm_pipeline *dispatch, const nm_pipeline *owner, uint64_t base);
void nm_pipeline_free(nm_pipeline *);
// Encode only. Caller maps the private arena and attachments before submission.
// The first 0x6000 bytes are reserved for commands, ISA, state and fences.
nm_status nm_encode(const nm_pipeline *, const nm_bindings *, void *arena, size_t capacity,
                    size_t *batch_bytes);
