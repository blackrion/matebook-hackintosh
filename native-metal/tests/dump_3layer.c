// SPDX-License-Identifier: MIT
#include "../compiler/air_render.h"
#include "../compiler/air_to_intel.h"
#include "image_audit.h"
#include <sys/stat.h>
#include <unistd.h>

static bool dump_entry(const nm_metallib_fn_t *fn, char *error, size_t cap) {
    FILE *bc = fopen("input.bc", "wb");
    if (!bc) return false;
    size_t written = fwrite(fn->bitcode, 1, fn->bitcode_size, bc);
    if (fclose(bc) || written != fn->bitcode_size) return false;
    nm_air_module_t m = {0};
    if (!nm_air_bc_decode(fn->bitcode, fn->bitcode_size, fn->name, &m, error, cap))
        return false;
    bool ok, validated = false;
    if (m.stage == NM_AIR_STAGE_KERNEL) {
        nm_intel_cs_binary_t bin = {0};
        ok = nm_compile_air_to_intel_cs(&m, 32, &bin, error, cap) && bin.validated;
        nm_intel_cs_binary_dispose(&bin);
    } else {
        ok = nm_compile_stage(&m, &validated, error, cap) && validated;
    }
    nm_air_module_dispose(&m);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 2;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }
    char error[768] = {0};
    nm_metallib_t lib = {0};
    uint8_t *data = NULL;
    int status = 1;
    if (fseek(fp, 0, SEEK_END)) goto done;
    long size = ftell(fp);
    if (fseek(fp, 0, SEEK_SET)) goto done;
    if (size <= 0 || !(data = malloc(size)) || fread(data, 1, size, fp) != (size_t)size ||
        !nm_metallib_parse(data, size, &lib, error, sizeof(error))) goto done;
    unsigned count = 0;
    for (size_t i = 0; i < lib.function_count; i++) {
        const nm_metallib_fn_t *fn = &lib.functions[i];
        if (fn->stage > NM_AIR_STAGE_KERNEL || (argc == 3 && strcmp(fn->name, argv[2]))) continue;
        char dir[32];
        snprintf(dir, sizeof(dir), "%06u", ++count);
        if (mkdir(dir, 0700) || chdir(dir)) goto done;
        printf("%s %s\n", dir, fn->name);
        if (!dump_entry(fn, error, sizeof(error)) || chdir("..")) goto done;
    }
    if (count && audit_passed(audit_loaded_images())) status = 0;
done:
    if (status) fprintf(stderr, "dump failed: %s\n", *error ? error : "check entry and input");
    nm_metallib_dispose(&lib);
    free(data);
    fclose(fp);
    return status;
}
