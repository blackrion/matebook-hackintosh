// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/reflection.h"
#include "../compiler/air_render.h"
#include "../compiler/air_to_intel.h"

typedef enum { NM_OK, NM_INVALID, NM_SLOT, NM_MISSING, NM_RANGE, NM_UNSUPPORTED,
               NM_COMPILE, NM_LAYOUT } nm_status;
typedef struct { uint64_t va, bytes; } nm_range;
typedef enum { NM_BGRA8, NM_RGBA8, NM_RGB10A2 } nm_format;
typedef struct {
    nm_range memory;
    unsigned width, height, pitch;
    nm_format format;
    bool tile4;
    unsigned layers; // depth or array length, zero for 2D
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
    unsigned vertices, groups[3];
    bool strip, blend;
    enum { NM_NO_CULL, NM_FRONT, NM_BACK } cull;
} nm_bindings;
typedef struct {
    nm_pipeline_reflection reflection;
    nm_intel_cs_binary_t cs;
    nm_render_program graphics;
} nm_pipeline;

// Modules are borrowed for compilation only. NULL fragment selects compute.
nm_status nm_link(nm_pipeline *, const nm_air_module_t *, const nm_air_module_t *,
                  const nm_vertex_layout attributes[16], bool depth, bool stencil, unsigned local_x);
// Ordinals address the direct AIR64 slice. SIZE_MAX fragment selects compute.
nm_status nm_link_library(nm_pipeline *, const uint8_t *data, size_t length,
                          size_t first, size_t fragment, const nm_vertex_layout attributes[16],
                          bool depth, bool stencil, unsigned local_x);
void nm_pipeline_free(nm_pipeline *);
// Encode only. Caller maps the private arena and attachments before submission.
// The first 0x6000 bytes are reserved for commands, ISA, state and fences.
nm_status nm_encode(const nm_pipeline *, const nm_bindings *, void *arena, size_t capacity,
                    size_t *batch_bytes);
