// SPDX-License-Identifier: MIT
#pragma once
#include "../air/air_bc.h"
#include "intel/compiler/brw/brw_compiler.h"
#include "intel/common/intel_l3_config.h"

typedef struct {
    void *ctx;
    const struct intel_device_info *dev;
    bool sampled;
    struct brw_vs_prog_data vs;
    struct brw_fs_prog_data fs;
    const unsigned *vs_code, *fs_code;
    struct intel_urb_config urb;
    unsigned vs_threads, ps_threads, push_kb;
} nm_render_program;

// All code and prog_data pointers belong to ctx until nm_render_dispose.
bool nm_compile_render(const nm_air_module_t *vs, const nm_air_module_t *fs,
                       nm_render_program *program);
void nm_render_dispose(nm_render_program *program);
