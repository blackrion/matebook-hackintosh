// SPDX-License-Identifier: MIT
#include "../air/metallib.h"
#include "../air/air_bc.h"

#include <stdio.h>
#include <stdlib.h>

static const char *arg_kind_str(nm_air_arg_kind_t k) {
    switch (k) {
    case NM_ARG_BUFFER: return "buffer";
    case NM_ARG_THREAD_POSITION_IN_GRID: return "thread_position_in_grid";
    case NM_ARG_THREADGROUP_POSITION_IN_GRID: return "threadgroup_position_in_grid";
    case NM_ARG_THREAD_POSITION_IN_THREADGROUP: return "thread_position_in_threadgroup";
    default: return "unknown";
    }
}

static const char *op_kind_str(nm_bc_op_kind_t k) {
    switch (k) {
    case NM_OP_CAST:  return "CAST";
    case NM_OP_GEP:   return "GEP";
    case NM_OP_LOAD:  return "LOAD";
    case NM_OP_STORE: return "STORE";
    case NM_OP_BINOP: return "BINOP";
    case NM_OP_RET:   return "RET";
    default: return "?";
    }
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "/tmp/native-metal-proto/vec_add.metallib";
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror("fopen"); return 1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        fclose(fp); free(buf); return 1;
    }
    fclose(fp);

    nm_metallib_t lib;
    char err[256] = {0};
    if (!nm_metallib_parse(buf, (size_t)sz, &lib, err, sizeof(err))) {
        fprintf(stderr, "nm_metallib_parse failed: %s\n", err);
        free(buf);
        return 1;
    }
    const nm_metallib_fn_t *va = nm_metallib_find(&lib, "vec_add");
    if (!va) {
        fprintf(stderr, "vec_add not found\n");
        nm_metallib_dispose(&lib); free(buf); return 1;
    }

    nm_air_module_t mod;
    if (!nm_air_bc_decode(va->bitcode, va->bitcode_size, va->name, &mod, err, sizeof(err))) {
        fprintf(stderr, "nm_air_bc_decode failed: %s\n", err);
        nm_metallib_dispose(&lib); free(buf); return 1;
    }

    printf("Decoded AIR kernel '%s': types=%u values=%u first_param=%u params=%u args=%u insts=%u\n",
           mod.kernel_name, mod.type_count, mod.value_count,
           mod.first_param_val_id, mod.kernel_param_count, mod.arg_count, mod.inst_count);
    for (uint32_t i = 0; i < mod.arg_count; ++i) {
        const nm_air_arg_t *a = &mod.args[i];
        printf("  arg[%u]: param=%u kind=%s buf_idx=%u as=%u rw=%d ty=%u\n",
               i, a->param_index, arg_kind_str(a->kind), a->buffer_index,
               a->addr_space, (int)a->writable, a->type_id);
    }
    for (uint32_t i = 0; i < mod.inst_count; ++i) {
        const nm_bc_inst_t *in = &mod.insts[i];
        printf("  inst[%u]: %-5s dst=%%%u ty=%u subop=%u op0=%%%u op1=%%%u flags=%u\n",
               i, op_kind_str(in->kind), in->dst_val, in->dst_type,
               in->subop, in->op0, in->op1, in->flags);
    }

    bool valid = mod.arg_count == 4 && mod.kernel_param_count == 4 &&
                 mod.args[3].kind == NM_ARG_THREAD_POSITION_IN_GRID &&
                 mod.args[3].param_index == 3;
    for (uint32_t i = 0; valid && i < 3; ++i) {
        const nm_air_arg_t *a = &mod.args[i];
        valid = a->kind == NM_ARG_BUFFER && a->buffer_index == i &&
                a->param_index == i && a->addr_space == 1 && a->writable == (i == 2);
    }
    if (!valid) fprintf(stderr, "unexpected vec_add kernel bindings\n");
    nm_air_module_dispose(&mod);
    nm_metallib_dispose(&lib);
    free(buf);
    return valid ? 0 : 1;
}
