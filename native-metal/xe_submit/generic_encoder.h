// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/reflection.h"
#include "../compiler/air_render.h"
#include "../compiler/air_to_intel.h"

typedef enum { NM_OK, NM_INVALID, NM_SLOT, NM_MISSING, NM_RANGE, NM_UNSUPPORTED,
               NM_COMPILE, NM_LAYOUT } nm_status;
typedef struct { uint64_t va, bytes; } nm_range;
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

typedef enum { NM_BGRA8, NM_RGBA8, NM_RGB10A2, NM_BGRA8_SRGB, NM_RG11B10F,
               NM_RGBA16F, NM_R32F, NM_RG32F, NM_R8, NM_RG8, NM_R16, NM_RG16 } nm_format;
typedef struct {
    nm_range memory;
    unsigned width, height, pitch;
    nm_format format;
    bool tile4;
    unsigned layers; // depth or array length, zero for 2D
    bool msaa4; // Tile64 ARRAY, mutually exclusive with tile4
} nm_image;
typedef struct {
    nm_range buffers[31];
    nm_image textures[16];
    enum { NM_UNBOUND, NM_NEAREST, NM_LINEAR } samplers[16];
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
    nm_range indirect;
    const nm_va *vm; // required, with the same base as the linked pipeline
    bool strip, blend;
    enum { NM_NO_CULL, NM_FRONT, NM_BACK } cull;
} nm_bindings;
typedef struct {
    uint64_t base;
    nm_pipeline_reflection reflection;
    nm_intel_cs_binary_t cs;
    nm_render_program graphics;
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
void nm_pipeline_free(nm_pipeline *);
// Encode only. Caller maps the private arena and attachments before submission.
// The first 0x6000 bytes are reserved for commands, ISA, state and fences.
nm_status nm_encode(const nm_pipeline *, const nm_bindings *, void *arena, size_t capacity,
                    size_t *batch_bytes);
