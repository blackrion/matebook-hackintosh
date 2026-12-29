// SPDX-License-Identifier: MIT
#include "air_to_intel.h"
#include "air_render.h"
#include "intel/common/intel_compute_slm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "intel/compiler/brw/brw_compiler.h"
#include "intel/compiler/brw/brw_nir.h"
#include "intel/dev/intel_debug.h"
#include "intel/dev/intel_device_info.h"
#include "util/ralloc.h"
#include "dump.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void brw_log_noop(void *data, unsigned *id, const char *fmt, ...) {
    (void)data; (void)id; (void)fmt;
}

bool nm_compile_air_to_intel_cs(const nm_air_module_t *mod,
                                uint32_t local_size_x,
                                nm_intel_cs_binary_t *out,
                                char *err, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    if (err && err_cap) err[0] = '\0';
    if (!mod || mod->stage != NM_AIR_STAGE_KERNEL || local_size_x == 0 || local_size_x > 1024) {
        if (err && err_cap) snprintf(err, err_cap, "invalid arguments");
        return false;
    }

    double t0 = now_ms();
    process_intel_debug_variable();
    glsl_type_singleton_init_or_ref();

    // Target strictly HUAWEI MateBook 14 2024: Intel Meteor Lake Xe-LPG (8086:7D55, gfx 12.70)
    struct intel_device_info devinfo;
    memset(&devinfo, 0, sizeof(devinfo));
    if (!intel_get_device_info_for_build(0x7d55, &devinfo)) {
        if (err && err_cap) snprintf(err, err_cap, "intel_get_device_info_for_build(0x7d55) failed");
        glsl_type_singleton_decref();
        return false;
    }

    devinfo.mem_alignment = 4096;
    void *mem_ctx = ralloc_context(NULL);
    struct brw_compiler *compiler = brw_compiler_create(mem_ctx, &devinfo);
    if (!compiler) {
        ralloc_free(mem_ctx);
        if (err && err_cap) snprintf(err, err_cap, "brw_compiler_create failed");
        glsl_type_singleton_decref();
        return false;
    }
    compiler->shader_debug_log = brw_log_noop;
    compiler->shader_perf_log = brw_log_noop;

    uint32_t num_buffers = 0;
    nir_shader *nir = nm_lower_cs(mod, compiler, mem_ctx, local_size_x, &num_buffers, err, err_cap);
    if (!nir) {
        ralloc_free(mem_ctx);
        glsl_type_singleton_decref();
        return false;
    }
    if (mod->specialization) {
        bool progress;
        do {
            progress = nir_opt_constant_folding(nir);
            progress |= nir_opt_dead_cf(nir);
            progress |= nir_opt_dce(nir);
        } while (progress);
        nir_validate_shader(nir,"specialized AIR");
    }
    out->validated = true;


    struct brw_nir_compiler_opts nir_opts = {0};
    // Explicit MPS polling loops produce large live sets under global code
    // motion. Keep loop-invariant motion in both BRW optimization phases.
    if (mod->strided_callbacks) {
        // The declaration belongs to the module, calls can be in helpers.
        for (unsigned i=0; i<mod->first_param_val_id; i++) {
            if (!strcmp(mod->values[i].name,"llvm.agx3.yield")) {
                nir_opts.code_motion=INTEL_CODE_MOTION_LICM;
                break;
            }
        }
    }
    // Large bodies already have thousands of SSA definitions. Avoid
    // duplicating loops, and batch spills so each failed graph coloring
    // relieves more than one live range. Required SIMD widths still win.
    if (nir_shader_get_entrypoint(nir)->ssa_alloc > 1500) {
        compiler->nir_options[MESA_SHADER_COMPUTE].max_unroll_iterations=0;
        nir_opts.code_motion=INTEL_CODE_MOTION_LICM;
        compiler->spilling_rate=4;
        compiler->register_pressure_threshold=64;
    }
    dump_nir(nir, "before.nir");
    brw_preprocess_nir(compiler, nir, &nir_opts);
    dump_nir(nir, "after.nir");
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

    nir_lower_compute_system_values_options csv_opts = {0};
    nir_lower_compute_system_values(nir, &csv_opts);

    struct brw_cs_prog_key key;
    memset(&key, 0, sizeof(key));
    key.base.code_motion=nir_opts.code_motion;

    struct brw_cs_prog_data prog_data;
    memset(&prog_data, 0, sizeof(prog_data));

    brw_nir_lower_cs_intrinsics(nir, &devinfo, &prog_data);

    struct brw_compile_params params;
    memset(&params, 0, sizeof(params));
    params.mem_ctx = mem_ctx;
    params.nir = nir;
    params.key = &key.base;
    params.prog_data = &prog_data.base;

    dump_begin(&params);
    const unsigned *assembly = brw_compile(compiler, &params);
    dump_end(&params);
    dump_eu(&devinfo, assembly, params.prog_data);
    if (!assembly || prog_data.base.program_size == 0) {
        if (err && err_cap) {
            snprintf(err, err_cap, "brw_compile failed: %s",
                     params.error_str ? params.error_str : "unknown error");
        }
        ralloc_free(mem_ctx);
        glsl_type_singleton_decref();
        return false;
    }

    if (!nm_copy_table_relocs(mod->table_relocs,&prog_data.base)) {
        ralloc_free(mem_ctx);
        glsl_type_singleton_decref();
        if (err && err_cap) snprintf(err, err_cap, "unsupported table relocation");
        return false;
    }
    struct intel_cs_dispatch_info disp = brw_cs_get_dispatch_info(&devinfo, &prog_data, NULL);

    out->binary = (uint8_t *)malloc(prog_data.base.program_size);
    if (!out->binary) {
        ralloc_free(mem_ctx);
        glsl_type_singleton_decref();
        if (err && err_cap) snprintf(err, err_cap, "out of memory");
        return false;
    }
    memcpy(out->binary, assembly, prog_data.base.program_size);
    out->binary_size = prog_data.base.program_size;
    out->simd_size = disp.simd_size;
    out->prog_offset = brw_cs_prog_data_prog_offset(&prog_data, disp.simd_size);
    out->local_size[0] = prog_data.local_size[0];
    out->local_size[1] = prog_data.local_size[1];
    out->local_size[2] = prog_data.local_size[2];
    out->push_size = prog_data.push.cross_thread.size + prog_data.push.per_thread.size;
    out->curbe_read_length = prog_data.push.cross_thread.regs + prog_data.push.per_thread.regs;
    out->scratch_bytes = prog_data.base.total_scratch;
    out->shared_bytes = prog_data.base.total_shared;
    out->uses_barrier = prog_data.uses_barrier;
    if (out->shared_bytes)
        out->preferred_slm = intel_compute_preferred_slm_calc_encode_size(
            &devinfo,out->shared_bytes,local_size_x,disp.simd_size);
    out->grf_count = prog_data.base.grf_used;
    out->threads_per_tg = disp.threads;
    out->right_mask = disp.right_mask;
    out->generate_local_id = prog_data.generate_local_id;
    out->walk_order = (uint8_t)prog_data.walk_order;
    out->max_cs_threads = devinfo.max_cs_threads * devinfo.subslice_total;
    out->uses_inline_data = brw_shader_stage_has_inline_data(&devinfo, MESA_SHADER_COMPUTE);
    out->num_buffers = num_buffers;
    out->compile_ms = now_ms() - t0;

    ralloc_free(mem_ctx);
    glsl_type_singleton_decref();
    return true;
}

void nm_intel_cs_binary_dispose(nm_intel_cs_binary_t *bin) {
    if (!bin) return;
    free(bin->binary);
    memset(bin, 0, sizeof(*bin));
}
