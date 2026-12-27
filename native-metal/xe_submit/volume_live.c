// SPDX-License-Identifier: MIT
#define NM_VOLUME
#define NM_TEXTURE_SIDE 64
#include "texture_dispatch.h"

static bool cube;
static bool verify(const uint32_t *pixels, bool io, bool tiled) {
    unsigned errors=0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        unsigned slice=(x/64+4*((y/64)%2))%(cube?6:8);
        unsigned r=4*(x%64), g=4*(y%64), b=16+32*slice;
        uint32_t want=0xff000000u | (r<<16 | g<<8 | b);
        if (pixels[y*SIDE+x]!=want && errors++<6)
            fprintf(stderr,"(%u,%u) got %08x expected %08x\n",x,y,pixels[y*SIDE+x],want);
    }
    printf("%s dispatch + draw BGRA8 sample/read exact=%u/65536\n",cube?"cube":"3D",65536-errors);
    return io && !tiled && !errors;
}

static int run_volume(const char *path, bool offline, bool use_cube) {
    cube=use_cube;
    nm_air_module_t cs={0}, vs={0}, fs={0};
    uint8_t *image=calloc(1,RT), *draw=calloc(1,RT);
    bool ok=image && draw && decode_stage(path,cube?"cube_write":"volume_write",&cs,NULL) &&
        decode_stage(path,"quad_vs",&vs,NULL) && decode_stage(path,cube?"cube_fs":"volume_fs",&fs,NULL) &&
        fs.arg_count==3 && fs.args[0].kind==NM_ARG_POSITION &&
        fs.args[1].kind==NM_ARG_TEXTURE && fs.args[2].kind==NM_ARG_SAMPLER &&
        !fs.args[1].buffer_index && !fs.args[2].buffer_index;
    enum scene_kind kind=cube?CUBE:VOLUME;
    if (ok) ok=texture_dispatch(image,&cs,kind) && prepare(draw,kind,&vs,&fs);
    if (ok && !offline) {
        scene test={.background=background,.verify=verify,.draws=1,.resolve_commands=draw};
        ok=!submit(image,true,false,&test,true);
    }
    nm_air_module_dispose(&cs);
    nm_air_module_dispose(&vs);
    nm_air_module_dispose(&fs);
    free(image);
    free(draw);
    return !ok || !audit_passed(audit_loaded_images());
}

int main(int argc, char **argv) {
    bool offline=argc==3 && !strcmp(argv[1],"--offline");
    if (argc!=2 && !offline) return 1;
    return run_volume(argv[argc-1],offline,false) || run_volume(argv[argc-1],offline,true);
}
