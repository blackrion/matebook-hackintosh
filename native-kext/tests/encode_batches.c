// SPDX-License-Identifier: MIT
// Offline M1 packet and state images for the sealed profiles and host tests.
#include "xe_submit/generic_encoder.h"
#define NM_TWO_LAYERS
#include "xe_submit/render_batch.h"
#include "xe_submit/compute_batch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { XeBase=0xfe0000, XeData=0x6000, XeDepth=0x20000, XeRT=0xe0000, XePlane=256*256*4 };
static uint64_t address(unsigned index) { return BASE + RT + (index << 24); }

#define EMIT(cmd, ...) do { struct GFX125_##cmd packet = { GFX125_##cmd##_header, __VA_ARGS__ }; \
    GFX125_##cmd##_pack(NULL,dw,&packet); dw += GFX125_##cmd##_length; } while (0)
static size_t encodeCopy(uint8_t *mem, unsigned rows, bool src, bool dst) {
    uint32_t *dw = (uint32_t *)mem;
    // Gen12.5 MTL UC MOCS index 9 starts one bit above the packer's field.
    EMIT(XY_BLOCK_COPY_BLT, .ColorDepth=XY_BPP_32_BIT,.DestinationX2=SIDE,.DestinationY2=rows,
         .SourceBaseAddress=address(0),.DestinationBaseAddress=address(1),
         .SourceTargetMemory=XY_MEM_SYSTEM,.DestinationTargetMemory=XY_MEM_SYSTEM,
         .SourceMOCS=9<<1,.DestinationMOCS=9<<1,
         .SourcePitch=(src ? SIDE : SIDE*4)-1,.DestinationPitch=(dst ? SIDE : SIDE*4)-1,
         .SourceTiling=src ? XY_TILE_4 : XY_TILE_LINEAR,.DestinationTiling=dst ? XY_TILE_4 : XY_TILE_LINEAR,
         .SourceSurfaceType=XY_SURFTYPE_2D,.DestinationSurfaceType=XY_SURFTYPE_2D,
         .SourceSurfaceWidth=SIDE-1,.SourceSurfaceHeight=rows-1,
         .DestinationSurfaceWidth=SIDE-1,.DestinationSurfaceHeight=rows-1,
         .SourceHorizontalAlign=HALIGN_128,.DestinationHorizontalAlign=HALIGN_128,
         .SourceVerticalAlign=VALIGN_4,.DestinationVerticalAlign=VALIGN_4);
    EMIT(MI_FLUSH_DW,.PostSyncOperation=WriteImmediateData,.DestinationAddressType=DAT_PPGTT,
         .Address=BASE+SYNC+8,.ImmediateData=POST);
    EMIT(MI_BATCH_BUFFER_END);
#undef EMIT
    return (uint8_t *)dw-mem;
}

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

static nm_air_module_t load(const char *path,const char *name) {
    static unsigned char data[2][65536];
    unsigned i=!strcmp(name,"vec_add");
    FILE *f=fopen(path,"rb");
    CHECK(f);
    size_t n=fread(data[i],1,sizeof(data[i]),f);
    CHECK(feof(f) && !fclose(f));
    nm_metallib_t lib={0};
    nm_air_module_t m={0};
    char err[256]={0};
    CHECK(nm_metallib_parse(data[i],n,&lib,err,sizeof(err)));
    const nm_metallib_fn_t *fn=nm_metallib_find(&lib,name);
    CHECK(fn && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,sizeof(err)));
    nm_metallib_dispose(&lib);
    return m;
}

static uint8_t image[BYTES];
static void save(const char *path,size_t bytes,const char *program,unsigned span) {
    if (program) {
        FILE *out=fopen(program,"wb");
        CHECK(out && fwrite(image+VS_OFFSET,1,span,out)==span && !fclose(out));
    }
    FILE *f=fopen(path,"wb");
    CHECK(f && bytes && bytes<=VS_OFFSET && !(bytes%4));
    CHECK(fwrite(image,1,bytes,f)==bytes && !fclose(f));
    memset(image,0,sizeof(image));
}

static void extended(unsigned fixture) {
    bool compute=fixture==7, ms=fixture==8;
    nm_air_module_t a=compute ? load("build/slm_reduce.metallib","slm_reduce") :
        load("build/msaa4x.metallib","edge_vs");
    nm_air_module_t f={0};
    if (!compute) f=load("build/msaa4x.metallib","edge_fs");
    nm_va vm={0};
    nm_range inputs = {0}, out = {0};
    CHECK(!nm_va_init(&vm,XeBase,XeRT+4*XePlane));
    CHECK(!nm_va_alloc(&vm,(ms ? XeDepth+4*XePlane:XeRT)-XeData,4096,&inputs));
    if (ms) out=(nm_range){XeBase+XeDepth,4*XePlane};
    else CHECK(!nm_va_alloc(&vm,4*XePlane,4096,&out));
    nm_pipeline pipe={0};
    nm_bindings b={.vm=&vm,.groups={64,1,1},.vertices=3,.viewport={0,0,256,256},.scissor={0,0,256,256}};
    if (compute) {
        CHECK(!nm_link_at(&pipe,&a,NULL,NULL,false,false,64,&vm) && pipe.cs.shared_bytes);
        b.stages[2].buffers[0]=inputs;
        b.stages[2].buffers[2]=out;
    } else {
        CHECK(!(ms ? nm_link_msaa4(&pipe,&a,&f,NULL,&vm) :
                      nm_link_at(&pipe,&a,&f,NULL,false,false,0,&vm)));
        b.color_attachments[0]=(nm_image){.memory=out,.width=256,.height=256,
            .pitch=1024,.format=NM_BGRA8,.msaa4=ms};
        if (!ms) {
            b.index_type=fixture==9 ? NM_U16:NM_U32;
            b.indices=inputs;
        }
    }
    size_t bytes=0;
    nm_status result=nm_encode(&pipe,&b,image,sizeof(image),&bytes);
    if (result) fprintf(stderr,"fixture %u: nm_encode status %d, target %#llx\n",fixture,result,out.va);
    CHECK(!result && bytes && bytes<=4096);
    char path[64];
    snprintf(path,sizeof(path),"build/reflected%u.bin",fixture);
    FILE *file=fopen(path,"wb");
    CHECK(file && fwrite(image,1,XeRT,file)==XeRT && !fclose(file));
    nm_pipeline_free(&pipe);
    nm_va_destroy(&vm);
    nm_air_module_dispose(&a);
    if (!compute) nm_air_module_dispose(&f);
}

int main(void) {
    nm_air_module_t v=load("build/tri_render.metallib","tri_vs");
    nm_air_module_t p=load("build/tri_render.metallib","tri_fs");
    nm_air_module_t k=load("build/vec_add.metallib","vec_add");
    nm_render_program r={0};
    nm_intel_cs_binary_t cs={0};
    char err[256]={0};
    CHECK(nm_compile_render(&v,&p,&r) && r.validated && !r.sampled);
    CHECK(nm_compile_air_to_intel_cs(&k,32,&cs,err,sizeof(err)) && cs.validated);
    CHECK(r.vs.base.base.program_size<=4096 && r.fs.base.program_size<=4096 && cs.binary_size<=4096);
    memcpy(image+VS_OFFSET,r.vs_code,r.vs.base.base.program_size);
    memcpy(image+FS_OFFSET,r.fs_code,r.fs.base.program_size);
    save("build/triangle.dw",build_batch(image,&r,false,LOCAL,NULL,NULL),"build/triangle.state",3*4096);
    memcpy(image+VS_OFFSET,cs.binary,cs.binary_size);
    save("build/vector.dw",emit_compute_batch((uint32_t *)image,&cs,BASE+VS_OFFSET,
        address(0),address(1),address(2),BASE+SYNC+8,128,1,0),"build/vector.state",4096);
    save("build/copy.dw",encodeCopy(image,SIDE,false,true),NULL,0);
    save("build/linear.dw",encodeCopy(image,32,true,false),NULL,0);
    save("build/tiled.dw",encodeCopy(image,128,true,true),NULL,0);
    save("build/plain.dw",encodeCopy(image,1,false,false),NULL,0);
    for (unsigned i=7;i<=10;++i) extended(i);
    nm_render_dispose(&r);
    nm_intel_cs_binary_dispose(&cs);
    nm_air_module_dispose(&v);
    nm_air_module_dispose(&p);
    nm_air_module_dispose(&k);
}
