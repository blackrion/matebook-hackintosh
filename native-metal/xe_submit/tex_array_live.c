// SPDX-License-Identifier: MIT
#define NM_TEX_ARRAY
#include "compute_batch.h"
#include "edge_glass.h"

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

static bool compute(uint8_t *image, const nm_air_module_t *cs) {
    struct intel_device_info info={0};
    if (!intel_get_device_info_for_build(0x7d55,&info)) return false;
    info.mem_alignment=4096;
    struct isl_device dev={0};
    isl_device_init(&dev,&info);
    if (!array_surface(&dev,image+STATE+SURFACE,true)) return false;
    *(uint32_t *)(image+STATE+NM_CS_TABLE+4)=SURFACE;
    nm_intel_cs_binary_t bin={0};
    char err[256]={0};
    bool ok=cs->arg_count==2 && cs->args[0].kind==NM_ARG_TEXTURE && cs->args[0].writable &&
        !cs->args[0].buffer_index && cs->args[1].kind==NM_ARG_THREAD_POSITION_IN_GRID &&
        nm_compile_air_to_intel_cs(cs,32,&bin,err,sizeof(err)) && bin.validated && !bin.num_buffers &&
        !bin.scratch_bytes && !bin.push_size && !bin.shared_bytes && bin.binary_size<=4096 &&
        bin.prog_offset<bin.binary_size && bin.local_size[0]==32;
    if (ok) {
        memcpy(image+VS_OFFSET,bin.binary,bin.binary_size);
        const uint32_t grid[]={TEX_SIDE/32,TEX_SIDE,4};
        if (indirect) memcpy(image+SYNC+64,grid,sizeof(grid));
        size_t n=emit_compute_grid((uint32_t *)image,&bin,BASE+VS_OFFSET,0,0,0,
            BASE+SYNC+8,grid[0],grid[1],BASE+STATE,grid[2],indirect ? BASE+SYNC+64 : 0);
        printf("CCS0 grid=4x128x4 SIMD%u ISA=%u batch=%zu indirect=%d\n",bin.simd_size,bin.binary_size,n,indirect);
        ok=n && n<=VS_OFFSET;
    }
    if (!ok) fprintf(stderr,"array_write %s\n",err);
    nm_intel_cs_binary_dispose(&bin);
    return ok;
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
    if (ok) ok=compute(image,&cs) && prepare(draw,indirect?ARRAY_INDIRECT:ARRAY_DIRECT,&vs,&fs);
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
