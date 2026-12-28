// SPDX-License-Identifier: MIT
#pragma once

#ifdef NM_DUMP_3LAYER
#include "intel/compiler/gen/gen.h"

// brw_shader::debug_optimizer writes brw_print_instructions snapshots here.
static inline void dump_begin(struct brw_compile_params *params) {
    params->archiver = debug_archiver_open(params->mem_ctx, "shader", "7D55");
    if (!params->archiver) exit(1);
}

static inline void dump_end(struct brw_compile_params *params) {
    debug_archiver_close(params->archiver);
    params->archiver = NULL;
}

static inline void dump_nir(nir_shader *shader, const char *path) {
    FILE *fp = fopen(path, "w");
    if (!fp) { perror(path); exit(1); }
    nir_print_shader(shader, fp);
    if (ferror(fp) || fclose(fp)) exit(1);
}

static inline void dump_eu(const struct intel_device_info *dev, const unsigned *code,
                           const struct brw_stage_prog_data *data) {
    if (!code) return;
    // brw_print_instructions consumes pre-encoding BRW IR. Decode the actual
    // compacted EU bytes, excluding the inline constant data section.
    FILE *fp = fopen("eu.txt", "w");
    if (!fp) { perror("eu.txt"); exit(1); }
    gen_print_params params = {
        .devinfo = dev, .fp = fp, .raw_bytes = code,
        .raw_bytes_size = data->const_data_size ? data->const_data_offset : data->program_size,
        .flags = GEN_PRINT_BYTE_OFFSETS | GEN_PRINT_IGNORE_ENV,
    };
    if (!gen_print(&params) || ferror(fp) || fclose(fp)) exit(1);
}
#else
#define dump_begin(params) ((void)0)
#define dump_end(params) ((void)0)
#define dump_nir(shader, path) ((void)0)
#define dump_eu(dev, code, data) ((void)0)
#endif
