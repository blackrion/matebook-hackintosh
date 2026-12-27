// SPDX-License-Identifier: MIT
#include "../xe_submit/render_scene.h"

static uint32_t background(bool tiled) {
    return tiled ? 0xc1234567u : 0xff123456u;
}

// All channels remain integral through [1,2,1]/4 and green tint.
static uint32_t texel(unsigned x, unsigned y) {
    return 0xff000000u | (8*(x%31)) | (8*((x^y)%30) << 8) |
           (((x/3 + y/5) & 1 ? 192u : 16u) << 16);
}

static uint32_t filtered(unsigned u, unsigned v, bool tiled) {
    uint32_t l = texel(u ? u-1 : u,v), c = texel(u,v);
    uint32_t r = texel(u+1 < TEX_SIDE ? u+1 : u,v);
    uint32_t pixel = tiled ? 0xc0000000u : 0xff000000u;
    for (unsigned i = 0; i < 3; i++) {
        unsigned shift = 8*i;
        unsigned sum = ((l >> shift)&255) + 2*((c >> shift)&255) + ((r >> shift)&255);
        unsigned value = sum / (i == 1 ? 8 : 4);
        pixel |= tiled ? quantize(value,1023) << (10*i) : value << (16-shift);
    }
    return pixel;
}

static bool verify(const uint32_t *pixels, bool textured, bool tiled) {
    unsigned bad = 0, inside = 0;
    for (int y = 0; y < SIDE; y++) {
        for (int x = 0; x < SIDE; x++) {
            int dx = 2*x+1-128, dy = 320-(2*y+1);
            bool hit = dx > 0 && dy > 0 && dx + 2*dy < 256;
            inside += hit;
            uint32_t expected = hit ? filtered(x-64,159-y,tiled) : background(tiled);
            uint32_t got = pixels[tiled ? tile4_index(x,y) : y*SIDE+x];
            if (got != expected && bad++ < 5)
                fprintf(stderr,"(%d,%d) got=%08x expected=%08x\n",x,y,got,expected);
        }
    }
    printf("three-tap %s inside=%u matched=%u/65536 mismatches=%u\n",
           tiled ? "Tile4 UMA" : "BGRA8 IOSurface",inside,SIDE*SIDE-bad,bad);
    return textured && !bad && inside == 4096;
}

// Verify the actual AIR call graph and exercise the depth guard on a
// temporary same-signature self-call. The live draw decodes the file afresh.
static bool check_calls(const char *path) {
    FILE *fp = fopen(path,"rb");
    if (!fp) return false;
    uint8_t data[65536];
    size_t size = fread(data,1,sizeof(data),fp);
    fclose(fp);
    char err[256];
    nm_metallib_t lib = {0};
    nm_air_module_t m = {0};
    if (!nm_metallib_parse(data,size,&lib,err,sizeof(err))) return false;
    const nm_metallib_fn_t *f = nm_metallib_find(&lib,"tex_fs");
    bool ok = f && nm_air_bc_decode(f->bitcode,f->bitcode_size,f->name,&m,err,sizeof(err)) &&
              m.helper_count == 2;
    if (ok) {
        nm_air_module_t *blur = &m.helpers[0], *tap = &m.helpers[1];
        unsigned calls = 0;
        for (unsigned j = 0; j < blur->inst_count; j++) {
            nm_bc_inst_t *in = &blur->insts[j];
            if (in->kind == NM_OP_CALL && in->subop == tap->kernel_fn_val_id) {
                calls++;
                in->subop = blur->kernel_fn_val_id;
            }
        }
        bool valid = false;
        ok = calls == 3 && blur->kernel_fn_type_id == tap->kernel_fn_type_id &&
             !nm_compile_stage(&m,&valid,err,sizeof(err)) && !valid && strstr(err,"inline depth");
        if (ok) puts("Verified three nested tap calls and rejected recursive AIR");
    }
    nm_air_module_dispose(&m);
    nm_metallib_dispose(&lib);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 2 && !(argc == 3 && !strcmp(argv[2],"--offline"))) return 1;
    if (!check_calls(argv[1])) return 1;
    const scene test = {background, texel, verify, NULL, .draws = 1};
    return run_scene(argv[1],true,argc == 3,&test);
}
