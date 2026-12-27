// SPDX-License-Identifier: MIT
#define NM_TEX_ARRAY
#include "texture_dispatch.h"

static bool indirect;
static bool verify(const uint32_t *pixels, bool io, bool tiled) {
    unsigned errors=0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++) {
        unsigned slice=(x>=128)+2*(y>=128);
        unsigned r=2*(x%128), g=2*(y%128), b=32+64*slice;
        uint32_t want=0xff000000u | (indirect ? (b/2<<16 | g/2<<8 | r/2) : (r<<16 | g<<8 | b));
        if (pixels[y*SIDE+x]!=want && errors++<6)
            fprintf(stderr,"(%u,%u) got %08x expected %08x\n",x,y,pixels[y*SIDE+x],want);
    }
    printf("%s dispatch + draw BGRA8 array exact=%u/65536\n",indirect?"indirect":"direct",65536-errors);
    return io && !tiled && !errors;
}

int run_array(const char *path, bool offline, bool use_indirect) {
    indirect=use_indirect;
    nm_air_module_t cs={0}, vs={0}, fs={0};
    uint8_t *image=calloc(1,RT), *draw=calloc(1,RT);
    nm_func_const_t values[]={{0,NM_FC_BOOL,{indirect}},{1,NM_FC_F32,{indirect?0x3f000000:0x3f800000}}};
    nm_specialization spec={values,2};
    bool ok=image && draw && decode_stage(path,"array_write",&cs,NULL) &&
        decode_stage(path,"array_vs",&vs,NULL) && decode_stage(path,"array_fs",&fs,NULL) &&
        fs.constant_count==2 && fs.arg_count==3 && fs.args[0].kind==NM_ARG_POSITION &&
        fs.args[1].kind==NM_ARG_TEXTURE && fs.args[2].kind==NM_ARG_SAMPLER &&
        !fs.args[1].buffer_index && !fs.args[2].buffer_index;
    fs.specialization=&spec;
    enum scene_kind kind=indirect?ARRAY_INDIRECT:ARRAY_DIRECT;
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
