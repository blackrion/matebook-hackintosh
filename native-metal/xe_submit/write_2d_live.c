// SPDX-License-Identifier: MIT
#include "storage_2d.h"

static uint32_t clear_pixel(bool tiled) {
    (void)tiled;
    return SENTINEL;
}

static bool verify(const uint32_t *pixels, bool textured, bool tiled) {
    if (!textured || tiled) return false;
    unsigned errors = 0;
    for (unsigned y=0; y<SIDE; y++) {
        for (unsigned x=0; x<SIDE; x++) {
            uint32_t expected = 0xff000000u | x<<16 | y<<8 | (x^y);
            uint32_t got = pixels[y*SIDE+x];
            if (got != expected && errors++ < 8)
                fprintf(stderr,"(%u,%u) expected %08x got %08x\n",x,y,expected,got);
        }
    }
    printf("BGRA8 IOSurface %u/%u exact, errors=%u\n",SIDE*SIDE-errors,SIDE*SIDE,errors);
    return !errors;
}

static bool build(uint8_t *image, const nm_intel_cs_binary_t *bin) {
    if (!bind_storage_2d(image)) return false;
    memcpy(image+VS_OFFSET,bin->binary,bin->binary_size);
    size_t bytes = emit_compute_batch((uint32_t *)image,bin,BASE+VS_OFFSET,0,0,0,
                                      BASE+SYNC+8,SIDE/bin->local_size[0],SIDE,BASE+STATE);
    printf("SIMD%u ISA=%uB walker batch=%zuB BTI=1 pitch=%u groups=%ux%u\n",
           bin->simd_size,bin->binary_size,bytes,SIDE*4,SIDE/bin->local_size[0],SIDE);
    return bytes && bytes <= VS_OFFSET;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    FILE *fp = fopen(argv[argc-1],"rb");
    if (!fp) return 1;
    uint8_t data[65536];
    size_t n = fread(data,1,sizeof(data),fp);
    fclose(fp);
    char err[256] = {0};
    nm_metallib_t lib = {0};
    nm_air_module_t m = {0};
    nm_intel_cs_binary_t bin = {0};
    int status = 1;
    uint8_t *image = calloc(1,RT);
    if (!image || !nm_metallib_parse(data,n,&lib,err,sizeof(err))) goto done;
    const nm_metallib_fn_t *fn = nm_metallib_find(&lib,"write_2d");
    if (!fn || !nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,sizeof(err)) ||
        m.arg_count != 2 || m.args[0].kind != NM_ARG_TEXTURE || !m.args[0].writable ||
        m.args[0].buffer_index || m.args[1].kind != NM_ARG_THREAD_POSITION_IN_GRID) goto done;
    unsigned writes = 0;
    for (unsigned i=0; i<m.inst_count; i++)
        if (m.insts[i].kind == NM_OP_CALL &&
            !strcmp(m.values[m.insts[i].subop].name,"air.write_texture_2d.v4f32")) writes++;
    if (writes != 1 || !nm_compile_air_to_intel_cs(&m,32,&bin,err,sizeof(err)) ||
        !bin.validated || bin.scratch_bytes || bin.push_size || bin.num_buffers ||
        bin.binary_size > 4096 || bin.prog_offset >= bin.binary_size ||
        bin.local_size[0] != 32 || bin.local_size[1] != 1 || bin.local_size[2] != 1 ||
        !build(image,&bin)) goto done;
    const scene test = {.background=clear_pixel,.verify=verify,.draws=1};
    status = offline ? !audit_passed(audit_loaded_images()) : submit(image,true,false,&test,true);
done:
    if (status) fprintf(stderr,"write_2d failed %s\n",err);
    free(image);
    nm_intel_cs_binary_dispose(&bin);
    nm_air_module_dispose(&m);
    nm_metallib_dispose(&lib);
    return status;
}
