// SPDX-License-Identifier: MIT
#include "air_to_intel.h"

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

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static uint32_t type_bit_size(const nm_air_module_t *mod, uint32_t tid) {
    if (tid >= mod->type_count) return 32;
    const nm_bc_type_t *t = &mod->types[tid];
    switch (t->kind) {
    case NM_TY_FLOAT: return 32;
    case NM_TY_HALF:  return 16;
    case NM_TY_INT:   return t->bits ? t->bits : 32;
    case NM_TY_PTR:   return 64;
    default:          return 32;
    }
}

static bool type_is_float(const nm_air_module_t *mod, uint32_t tid) {
    if (tid >= mod->type_count) return false;
    return mod->types[tid].kind == NM_TY_FLOAT || mod->types[tid].kind == NM_TY_HALF;
}

static nir_shader *build_nir_from_air(const nm_air_module_t *mod,
                                      const struct brw_compiler *compiler,
                                      uint32_t local_size_x,
                                      uint32_t *num_buffers_out,
                                      char *err, size_t err_cap) {
    const nir_shader_compiler_options *opts =
        &compiler->nir_options[MESA_SHADER_COMPUTE];

    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, opts,
                                                   "%s",
                                                   mod->kernel_name[0] ? mod->kernel_name : "air_cs");
    nir_shader *nir = b.shader;
    nir->info.workgroup_size[0] = local_size_x;
    nir->info.workgroup_size[1] = 1;
    nir->info.workgroup_size[2] = 1;
    nir->info.workgroup_size_variable = false;

    nir_def **val_map = (nir_def **)calloc(mod->value_count ? mod->value_count : 1, sizeof(nir_def *));
    if (!val_map) {
        ralloc_free(nir);
        if (err && err_cap) snprintf(err, err_cap, "out of memory");
        return NULL;
    }

    // Materialize module integer constants on demand.
    for (uint32_t i = 0; i < mod->value_count; ++i) {
        if (mod->values[i].is_const) {
            uint32_t bits = type_bit_size(mod, mod->values[i].type_id);
            if (bits == 64) {
                val_map[i] = nir_imm_int64(&b, mod->values[i].const_i64);
            } else if (bits == 16) {
                val_map[i] = nir_imm_intN_t(&b, mod->values[i].const_i64, 16);
            } else {
                val_map[i] = nir_imm_int(&b, (int)mod->values[i].const_i64);
            }
        }
    }

    // Bind Metal kernel parameters:
    //   [[buffer(N)]]               -> 64-bit GPU VA loaded from inline push constant at offset N*8
    //   [[thread_position_in_grid]] -> load_global_invocation_id.x
    uint32_t max_buf = 0;
    for (uint32_t i = 0; i < mod->arg_count; ++i) {
        const nm_air_arg_t *a = &mod->args[i];
        uint32_t vid = mod->first_param_val_id + a->param_index;
        if (vid >= mod->value_count) continue;

        if (a->kind == NM_ARG_BUFFER) {
            if (a->buffer_index + 1 > max_buf) max_buf = a->buffer_index + 1;
            nir_def *ptr = nir_load_inline_data_intel(&b, 1, 64,
                                                      nir_imm_int(&b, (int)(a->buffer_index * 8u)),
                                                      .base = 0);
            val_map[vid] = ptr;
        } else if (a->kind == NM_ARG_THREAD_POSITION_IN_GRID) {
            nir_def *gid = nir_load_global_invocation_id(&b, 32);
            val_map[vid] = nir_channel(&b, gid, 0);
        } else if (a->kind == NM_ARG_THREADGROUP_POSITION_IN_GRID) {
            nir_def *wg = nir_load_workgroup_id(&b);
            val_map[vid] = nir_channel(&b, wg, 0);
        } else if (a->kind == NM_ARG_THREAD_POSITION_IN_THREADGROUP) {
            nir_def *lid = nir_load_local_invocation_id(&b);
            val_map[vid] = nir_channel(&b, lid, 0);
        }
    }
    nir->num_uniforms = max_buf * 8u;
    if (num_buffers_out) *num_buffers_out = max_buf;

    // Translate AIR SSA instructions directly to NIR.
    bool ok = true;
    for (uint32_t i = 0; i < mod->inst_count && ok; ++i) {
        const nm_bc_inst_t *in = &mod->insts[i];
        switch (in->kind) {
        case NM_OP_CAST: {
            nir_def *src = (in->op0 < mod->value_count) ? val_map[in->op0] : NULL;
            if (!src) { ok = false; break; }
            uint32_t dst_bits = type_bit_size(mod, in->dst_type);
            nir_def *res = NULL;
            switch (in->subop) {
            case 0: // TRUNC
                res = nir_u2uN(&b, src, dst_bits);
                break;
            case 1: // ZEXT
                res = nir_u2uN(&b, src, dst_bits);
                break;
            case 2: // SEXT
                res = nir_i2iN(&b, src, dst_bits);
                break;
            case 3: // FPTOUI
                res = nir_f2uN(&b, src, dst_bits);
                break;
            case 4: // FPTOSI
                res = nir_f2iN(&b, src, dst_bits);
                break;
            case 5: // UITOFP
                res = nir_u2fN(&b, src, dst_bits);
                break;
            case 6: // SITOFP
                res = nir_i2fN(&b, src, dst_bits);
                break;
            case 7: // FPTRUNC
            case 8: // FPEXT
                res = nir_f2fN(&b, src, dst_bits);
                break;
            case 11: // BITCAST
                res = src;
                break;
            default:
                if (err && err_cap) snprintf(err, err_cap, "unsupported CAST opcode %u", in->subop);
                ok = false;
                break;
            }
            if (ok && in->dst_val < mod->value_count) val_map[in->dst_val] = res;
            break;
        }
        case NM_OP_GEP: {
            if (in->count != 1) {
                if (err && err_cap) snprintf(err,err_cap,"CS multi-index GEP");
                ok = false;
                break;
            }
            nir_def *base = (in->op0 < mod->value_count) ? val_map[in->op0] : NULL;
            nir_def *idx  = (in->op1 < mod->value_count) ? val_map[in->op1] : NULL;
            if (!base || !idx) { ok = false; break; }
            if (idx->bit_size != 64) idx = nir_u2u64(&b, idx);
            uint32_t elem_bytes = type_bit_size(mod, in->dst_type) / 8u;
            if (elem_bytes == 0) elem_bytes = 4;
            nir_def *byte_off = nir_imul_imm(&b, idx, elem_bytes);
            nir_def *addr = nir_iadd(&b, base, byte_off);
            if (in->dst_val < mod->value_count) val_map[in->dst_val] = addr;
            break;
        }
        case NM_OP_LOAD: {
            nir_def *ptr = (in->op0 < mod->value_count) ? val_map[in->op0] : NULL;
            if (!ptr) { ok = false; break; }
            uint32_t bits = type_bit_size(mod, in->dst_type);
            nir_def *val = nir_load_global(&b, 1, bits, ptr,
                                           .align_mul = bits / 8u,
                                           .align_offset = 0);
            if (in->dst_val < mod->value_count) val_map[in->dst_val] = val;
            break;
        }
        case NM_OP_BINOP: {
            nir_def *lhs = (in->op0 < mod->value_count) ? val_map[in->op0] : NULL;
            nir_def *rhs = (in->op1 < mod->value_count) ? val_map[in->op1] : NULL;
            if (!lhs || !rhs) { ok = false; break; }
            bool is_fp = type_is_float(mod, in->dst_type);
            nir_def *res = NULL;
            if (is_fp) {
                switch (in->subop) {
                case 0: res = nir_fadd(&b, lhs, rhs); break;
                case 1: res = nir_fsub(&b, lhs, rhs); break;
                case 2: res = nir_fmul(&b, lhs, rhs); break;
                case 4: res = nir_fdiv(&b, lhs, rhs); break;
                default:
                    if (err && err_cap) snprintf(err, err_cap, "unsupported FP BINOP %u", in->subop);
                    ok = false;
                    break;
                }
            } else {
                switch (in->subop) {
                case 0: res = nir_iadd(&b, lhs, rhs); break;
                case 1: res = nir_isub(&b, lhs, rhs); break;
                case 2: res = nir_imul(&b, lhs, rhs); break;
                case 3: res = nir_udiv(&b, lhs, rhs); break;
                case 4: res = nir_idiv(&b, lhs, rhs); break;
                case 7: res = nir_ishl(&b, lhs, rhs); break;
                case 8: res = nir_ushr(&b, lhs, rhs); break;
                case 9: res = nir_ishr(&b, lhs, rhs); break;
                case 10: res = nir_iand(&b, lhs, rhs); break;
                case 11: res = nir_ior(&b, lhs, rhs); break;
                case 12: res = nir_ixor(&b, lhs, rhs); break;
                default:
                    if (err && err_cap) snprintf(err, err_cap, "unsupported INT BINOP %u", in->subop);
                    ok = false;
                    break;
                }
            }
            if (ok && in->dst_val < mod->value_count) val_map[in->dst_val] = res;
            break;
        }
        case NM_OP_STORE: {
            nir_def *ptr = (in->op0 < mod->value_count) ? val_map[in->op0] : NULL;
            nir_def *val = (in->op1 < mod->value_count) ? val_map[in->op1] : NULL;
            if (!ptr || !val) { ok = false; break; }
            nir_store_global(&b, val, ptr,
                             .write_mask = 1,
                             .align_mul = val->bit_size / 8u,
                             .align_offset = 0);
            break;
        }
        default:
            if (err && err_cap) {
                if (in->kind == NM_OP_EXTRACT_ELEMENT) snprintf(err,err_cap,"CS EXTRACTELEMENT");
                else if (in->kind == NM_OP_CALL) snprintf(err,err_cap,"CS CALL %s",mod->values[in->subop].name);
                else snprintf(err,err_cap,"CS unsupported op=%u",in->kind);
            }
            ok = false;
            break;
        case NM_OP_RET:
            break;
        }
    }

    free(val_map);
    if (!ok) {
        ralloc_free(nir);
        if (err && err_cap && err[0] == '\0') snprintf(err, err_cap, "AIR->NIR translation failed");
        return NULL;
    }

    nir_validate_shader(nir, "after AIR->NIR");
    return nir;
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
    nir_shader *nir = build_nir_from_air(mod, compiler, local_size_x, &num_buffers, err, err_cap);
    if (!nir) {
        ralloc_free(mem_ctx);
        glsl_type_singleton_decref();
        return false;
    }
    out->validated = true;
    ralloc_steal(mem_ctx, nir);

    struct brw_nir_compiler_opts nir_opts = {0};
    brw_preprocess_nir(compiler, nir, &nir_opts);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

    nir_lower_compute_system_values_options csv_opts = {0};
    nir_lower_compute_system_values(nir, &csv_opts);

    struct brw_cs_prog_key key;
    memset(&key, 0, sizeof(key));

    struct brw_cs_prog_data prog_data;
    memset(&prog_data, 0, sizeof(prog_data));

    brw_nir_lower_cs_intrinsics(nir, &devinfo, &prog_data);

    struct brw_compile_params params;
    memset(&params, 0, sizeof(params));
    params.mem_ctx = mem_ctx;
    params.nir = nir;
    params.key = &key.base;
    params.prog_data = &prog_data.base;

    const unsigned *assembly = brw_compile(compiler, &params);
    if (!assembly || prog_data.base.program_size == 0) {
        if (err && err_cap) {
            snprintf(err, err_cap, "brw_compile failed: %s",
                     params.error_str ? params.error_str : "unknown error");
        }
        ralloc_free(mem_ctx);
        glsl_type_singleton_decref();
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
