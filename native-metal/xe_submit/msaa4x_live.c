// SPDX-License-Identifier: MIT
#define NM_MSAA
#include "edge_glass.h"

static bool verify(const uint32_t *pixels, bool io, bool tiled) {
    const unsigned dx[] = {3,7,1,5}, dy[] = {1,3,5,7};
    unsigned count[5] = {0}, errors = 0;
    for (int y=0; y<SIDE; y++) for (int x=0; x<SIDE; x++) {
        unsigned hits=0;
        // Screen vertices (32,32), (208,32), (32,160). Work in eighths.
        if (x>=32 && y>=32) for (unsigned s=0; s<4; s++)
            hits += 8*(8*(x-32)+dx[s]) + 11*(8*(y-32)+dy[s]) < 8*8*176;
        uint32_t got = pixels[y*SIDE+x];
        uint32_t want = 0xff000000u | ((255*hits+2)/4)*0x010101u;
        if (got == want) count[hits]++;
        else if (errors++ < 6) fprintf(stderr,"(%d,%d) %08x expected %08x\n",x,y,got,want);
    }
    printf("MSAA4x exact=%u/65536 coverage 0/25/50/75/100%%=%u/%u/%u/%u/%u\n",
           SIDE*SIDE-errors,count[0],count[1],count[2],count[3],count[4]);
    return io && !tiled && !errors && count[0] && count[1] && count[2] && count[3] && count[4];
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    uint8_t *image = calloc(1,BYTES), *resolve = calloc(1,BYTES);
    bool ok = image && resolve;
    for (unsigned i=0; ok && i<2; i++) {
        nm_air_module_t vs={0}, fs={0};
        ok = decode_stage(argv[argc-1],i ? "resolve_vs" : "edge_vs",&vs,NULL) &&
             decode_stage(argv[argc-1],i ? "resolve_fs" : "edge_fs",&fs,NULL) &&
             (i ? fs.arg_count == 2 && fs.args[0].kind == NM_ARG_POSITION &&
              fs.args[1].kind == NM_ARG_TEXTURE && !fs.args[1].buffer_index : !fs.arg_count) &&
             prepare(i ? resolve : image,i ? RESOLVE : EDGE,&vs,&fs);
        nm_air_module_dispose(&vs);
        nm_air_module_dispose(&fs);
    }
    if (ok && !offline) {
        for (unsigned i=Z_OFFSET; i<RT; i+=4) *(uint32_t *)(image+i) = 0xff000000u;
        scene test = {.background=background,.verify=verify,.draws=1,.resolve_commands=resolve};
        ok = !submit(image,true,false,&test,false);
    }
    free(image);
    free(resolve);
    return !ok || !audit_passed(audit_loaded_images());
}
