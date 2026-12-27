// SPDX-License-Identifier: MIT
#include "../compiler/air_render.h"
#ifdef NDEBUG
#error SkyLight requires Mesa validation
#endif
#include "image_audit.h"
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    bool fixture = argc == 3 && !strcmp(argv[2],"--fixture");
    if (argc != 2 && !fixture) return 1;
    FILE *fp = fopen(argv[1], "rb");
    if (!fp || fseek(fp, 0, SEEK_END)) return 1;
    long size = ftell(fp);
    rewind(fp);
    uint8_t *data = size > 0 ? malloc(size) : NULL;
    if (!data || fread(data, 1, size, fp) != (size_t)size) return 1;
    fclose(fp);
    nm_metallib_t lib = {0};
    char err[768];
    if (!nm_metallib_parse(data, size, &lib, err, sizeof(err))) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    unsigned air = 0, nir = 0, isa = 0, vs = 0, vs_isa = 0, fs = 0;
    for (size_t i = 0; i < lib.function_count; i++) {
        alarm(5);
        nm_metallib_fn_t *f = lib.functions + i;
        nm_air_module_t m;
        printf("%s %s ", f->stage ? "FS" : "VS", f->name);
        fflush(stdout);
        bool ok = nm_air_bc_decode(f->bitcode, f->bitcode_size, f->name, &m, err, sizeof(err));
        ok = ok && m.stage == f->stage;
        vs += f->stage == NM_AIR_STAGE_VERTEX;
        fs += f->stage == NM_AIR_STAGE_FRAGMENT;
        air += ok;
        bool valid = false;
        unsigned bytes = ok ? nm_compile_stage(&m, &valid, err, sizeof(err)) : 0;
        nir += valid;
        isa += bytes != 0;
        vs_isa += bytes && f->stage == NM_AIR_STAGE_VERTEX;
        printf("AIR=%d NIR=%d ISA=%uB %s\n", ok, valid, bytes, err);
        nm_air_module_dispose(&m);
        alarm(0);
    }
    printf("AIR=%u/%zu NIR=%u/%zu ISA=%u/%zu VS=%u\n", air, lib.function_count, nir, lib.function_count, isa, lib.function_count, vs);
    printf("7D55 ISA VS=%u/%u FS=%u/%u\n",vs_isa,vs,isa-vs_isa,fs);
    bool pass = air == lib.function_count && nir == isa &&
                (fixture ? isa == 1 : vs == 7 && fs == 24 && vs_isa == 7 && isa == 31);
    nm_metallib_dispose(&lib);
    free(data);
    return !audit_passed(audit_loaded_images()) || !pass;
}
