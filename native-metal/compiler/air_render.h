// SPDX-License-Identifier: MIT
#pragma once
#include "../air/air_bc.h"
#include "intel/compiler/brw/brw_compiler.h"
#include "intel/common/intel_l3_config.h"

// Driver-owned IDs follow the range reserved by this BRW version.
enum { NM_TABLE_LOW = BRW_SHADER_RELOC_LAST_EMBEDDED_SAMPLER_HANDLE + 1,
       NM_TABLE_HIGH };
struct nm_table_relocs {
    struct intel_shader_reloc *entries;
    unsigned count;
};
bool nm_copy_table_relocs(struct nm_table_relocs *dst, const struct brw_stage_prog_data *stage);

typedef struct {
    void *ctx;
    const struct intel_device_info *dev;
    bool sampled, vertex_fetch;
    bool validated, multisample, dual_texture;
    char error[640];
    struct brw_vs_prog_data vs;
    struct brw_fs_prog_data fs;
    const unsigned *vs_code, *fs_code;
    struct intel_urb_config urb;
    unsigned vs_threads, ps_threads, push_kb;
} nm_render_program;

// All code and prog_data pointers belong to ctx until nm_render_dispose.
bool nm_compile_render_options(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       bool vertex_fetch, bool multisample, bool dual_texture, nm_render_program *program);
bool nm_compile_render_with_fetch(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       bool vertex_fetch, nm_render_program *program);
bool nm_compile_render(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       nm_render_program *program);
void nm_render_dispose(nm_render_program *program);

// Prototype PPGTT convention. Each read-only buffer has its own 4 KiB slot.
#define NM_BUFFER_VA(index) (UINT64_C(0xfe8000) + 4096ull * (index))
// Leave the larger dual-texture fragment program and state pages below buffer 0.
#define NM_DUAL_BUFFER_VA(index) (NM_BUFFER_VA(index) + 0x12000)
unsigned nm_compile_stage(const nm_air_module_t *m, bool *validated, char *error, size_t cap);

struct nir_shader *nm_lower_cs(const nm_air_module_t *m, const struct brw_compiler *compiler,
                               void *ctx, unsigned size, unsigned *buffers, char *err, size_t cap);
