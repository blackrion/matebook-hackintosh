// SPDX-License-Identifier: MIT
#include "../air/metallib.h"
#include "../air/air_bc.h"
#include "../compiler/air_to_intel.h"

#include "../tests/image_audit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "/tmp/native-metal-proto/vec_add.metallib";
    const char *entry = (argc > 2) ? argv[2] : "vec_add";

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

    char err[256] = {0};
    nm_metallib_t lib;
    if (!nm_metallib_parse(buf, (size_t)sz, &lib, err, sizeof(err))) {
        fprintf(stderr, "metallib parse failed: %s\n", err);
        free(buf); return 1;
    }
    const nm_metallib_fn_t *fn = nm_metallib_find(&lib, entry);
    if (!fn) {
        fprintf(stderr, "entry %s not found\n", entry);
        nm_metallib_dispose(&lib); free(buf); return 1;
    }

    nm_air_module_t mod;
    if (!nm_air_bc_decode(fn->bitcode, fn->bitcode_size, fn->name, &mod, err, sizeof(err))) {
        fprintf(stderr, "AIR bitcode decode failed: %s\n", err);
        nm_metallib_dispose(&lib); free(buf); return 1;
    }

    if (!strcmp(entry,"stack_switch")) {
        unsigned allocas=0, switches=0, selects=0, shuffles=0;
        for (unsigned i=0; i<mod.inst_count; i++) {
            const nm_bc_inst_t *op = mod.insts+i;
            allocas += op->kind == NM_OP_ALLOCA;
            switches += op->kind == NM_OP_SWITCH;
            shuffles += op->kind == NM_OP_SHUFFLE;
            selects += op->kind == NM_OP_SELECT && mod.types[mod.values[op->op2].type_id].kind == NM_TY_VECTOR;
        }
        printf("ALLOCA=%u SWITCH=%u VSELECT=%u SHUFFLEVECTOR=%u\n",allocas,switches,selects,shuffles);
        if (!allocas || !switches || !selects || !shuffles) return 1;
    }
    nm_intel_cs_binary_t bin;
    if (!nm_compile_air_to_intel_cs(&mod, 64, &bin, err, sizeof(err))) {
        fprintf(stderr, "AIR->NIR->Intel Xe-LPG compile failed: %s\n", err);
        nm_air_module_dispose(&mod); nm_metallib_dispose(&lib); free(buf); return 1;
    }

    if (!audit_passed(audit_loaded_images())) {
        nm_intel_cs_binary_dispose(&bin);
        nm_air_module_dispose(&mod); nm_metallib_dispose(&lib); free(buf);
        return 2;
    }

    printf("SUCCESS: Compiled real .metallib '%s' -> Intel Xe-LPG (8086:7D55, gfx 12.70) EU ISA\n", entry);
    printf("  zero-vulkan=true zero-libLLVM=true zero-spirv=true\n");
    printf("  compile_ms=%.3f binary_size=%u bytes prog_offset=%u simd=%u\n",
           bin.compile_ms, bin.binary_size, bin.prog_offset, bin.simd_size);
    printf("  local_size=(%u,%u,%u) threads_per_tg=%u right_mask=0x%x\n",
           bin.local_size[0], bin.local_size[1], bin.local_size[2],
           bin.threads_per_tg, bin.right_mask);
    printf("  push_size=%u curbe_regs=%u grf_used=%u inline_data=%d buffers=%u\n",
           bin.push_size, bin.curbe_read_length, bin.grf_count,
           (int)bin.uses_inline_data, bin.num_buffers);
    printf("  first 32 bytes ISA:");
    for (uint32_t i = 0; i < 32 && i < bin.binary_size; ++i) {
        printf(" %02x", bin.binary[i]);
    }
    printf("\n");

    nm_intel_cs_binary_dispose(&bin);
    nm_air_module_dispose(&mod);
    nm_metallib_dispose(&lib);
    free(buf);
    return 0;
}
