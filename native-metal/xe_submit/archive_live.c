// SPDX-License-Identifier: MIT
#include "../compiler/binary_archive.h"
#ifdef NM_ARCHIVE_BUILD
#include "render_scene.h"
#include "compute_batch.h"
#else
#include "surface_submit.h"
#endif

// One fixed PPGTT layout. Store packed gen125 binding/dispatch state, never
// compiler pointers, padding from host structs, or measured compile times.
typedef struct {
    uint8_t commands[VS_OFFSET];
    uint8_t state[SYNC-STATE];
} bindings;
enum { ADD, PIPE_TRI, ALT, PIPELINES, N=4096 };
static const nm_func_const_t values[]={
    {0,NM_FC_BOOL,{1}}, {1,NM_FC_F32,{0x3f000000}},
    {9,NM_FC_I32,{(uint32_t)-7}}, {27,NM_FC_U32,{341}}
};
static const nm_specialization spec={values,4};

#ifdef NM_ARCHIVE_BUILD
static bool compile(const char *path, const uint8_t *data, size_t size,
                    unsigned id, nm_pipeline *p, bindings *meta, uint8_t *image) {
    char err[256]={0};
    size_t bytes=0;
    if (id==PIPE_TRI) {
        nm_render_program r={0};
        if (!compile_library(path,false,false,LOCAL,&r,NULL)) return false;
        p->isa_size=r.vs.base.base.program_size;
        p->fragment_size=r.fs.base.program_size;
        p->fragment=image+FS_OFFSET;
        if (r.validated && r.vs.uses_vertexid && r.fs.dispatch_16 && !r.sampled &&
            !r.vs.base.base.total_scratch && !r.fs.base.total_scratch &&
            !r.fs.num_varying_inputs && p->isa_size && p->isa_size<=FS_OFFSET-VS_OFFSET &&
            p->fragment_size<=STATE-FS_OFFSET && r.fs.prog_offset_16<p->fragment_size &&
            !(r.fs.prog_offset_16%64)) {
            memcpy(image+VS_OFFSET,r.vs_code,p->isa_size);
            memcpy(image+FS_OFFSET,r.fs_code,p->fragment_size);
            bytes=build_batch(image,&r,false,LOCAL,NULL,NULL);
        }
        nm_render_dispose(&r);
    } else {
        nm_metallib_t lib={0};
        nm_air_module_t m={0};
        nm_intel_cs_binary_t cs={0};
        if (!nm_metallib_parse(data,size,&lib,err,sizeof(err))) return false;
        const nm_metallib_fn_t *fn=nm_metallib_find(&lib,id==ADD ? "vec_add" : "specialize");
        bool ok=fn && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,sizeof(err));
        if (id==ALT) m.specialization=&spec;
        if (ok && nm_compile_air_to_intel_cs(&m,32,&cs,err,sizeof(err)) &&
            cs.validated && !cs.scratch_bytes && !cs.shared_bytes && cs.uses_inline_data &&
            !cs.push_size && cs.num_buffers==(id==ADD ? 3u : 1u) &&
            cs.binary_size<=STATE-VS_OFFSET && cs.prog_offset<cs.binary_size &&
            cs.local_size[0]==32 && cs.local_size[1]==1 && cs.local_size[2]==1) {
            p->isa_size=cs.binary_size;
            memcpy(image+VS_OFFSET,cs.binary,p->isa_size);
            bytes=emit_compute_batch((uint32_t *)image,&cs,BASE+VS_OFFSET,
                BASE+(id==ADD ? TEX : RT),id==ADD ? BASE+TEX+4*N : 0,id==ADD ? BASE+RT : 0,
                BASE+SYNC+8,(id==ADD ? N : SIDE*SIDE)/32,1,0);
        }
        nm_intel_cs_binary_dispose(&cs);
        nm_air_module_dispose(&m);
        nm_metallib_dispose(&lib);
    }
    if (!bytes || bytes>VS_OFFSET) {
        fprintf(stderr,"pipeline %u failed %s\n",id,err);
        return false;
    }
    memcpy(meta->commands,image,bytes);
    memcpy(meta->state,image+STATE,sizeof(meta->state));
    p->metadata=(const uint8_t *)meta;
    p->metadata_size=sizeof(*meta);
    p->isa=image+VS_OFFSET;
    printf("pipeline %u ISA=%uB FS=%uB batch=%zuB\n",id,p->isa_size,p->fragment_size,bytes);
    return true;
}
#else
static unsigned current;
static bool verify(const uint32_t *pixels,bool io,bool tiled) {
    unsigned bad=0,active=0;
    for (unsigned i=0;i<SIDE*SIDE;i++) {
        uint32_t want=SENTINEL;
        if (current==PIPE_TRI) {
            int x=i%SIDE,y=i/SIDE,dx=2*x+1-128,dy=320-(2*y+1);
            if (dx>0 && dy>0 && dx+2*dy<256) {
                want=0xffff0080u | (((2*x+1)*255+256)/512)<<8;
                active++;
            }
        } else if (current==ALT || i<N) {
            float f=current==ALT ? (i^341u)*0.5f-7.f : i*3.f+1.f;
            memcpy(&want,&f,4);
            active++;
        }
        if (pixels[i]!=want && bad++<3)
            fprintf(stderr,"[%u] got %08x expected %08x\n",i,pixels[i],want);
    }
    printf("pipeline %u active=%u mismatches=%u exact=%u/65536\n",current,active,bad,SIDE*SIDE-bad);
    return !io && !tiled && !bad && active==(current==ALT ? SIDE*SIDE : N);
}

static bool restore(const nm_pipeline *p,unsigned id,uint8_t *image) {
    if (!p || p->kind!=(id==PIPE_TRI ? NM_RENDER : NM_COMPUTE) || p->metadata_size!=sizeof(bindings) ||
        p->isa_size>(id==PIPE_TRI ? FS_OFFSET : STATE)-VS_OFFSET || p->fragment_size>STATE-FS_OFFSET)
        return false;
    memcpy(image,p->metadata,VS_OFFSET);
    memcpy(image+STATE,p->metadata+VS_OFFSET,SYNC-STATE);
    memcpy(image+VS_OFFSET,p->isa,p->isa_size);
    if (p->fragment_size) memcpy(image+FS_OFFSET,p->fragment,p->fragment_size);
    return true;
}
#endif

int main(int argc,char **argv) {
    if (argc!=3) return 1;
    FILE *f=fopen(argv[2],"rb");
    if (!f) return 1;
    uint8_t data[256*1024];
    size_t size=fread(data,1,sizeof(data),f);
    bool ok=feof(f) && !ferror(f);
    fclose(f);
    nm_pipeline p[PIPELINES]={0};
    uint8_t *images=calloc(PIPELINES,BYTES);
    ok=ok && images && nm_pipeline_key(p,data,size,"vec_add",NULL,32,NULL) &&
        nm_pipeline_key(p+PIPE_TRI,data,size,"tri_vs","tri_fs",SIDE,NULL) &&
        nm_pipeline_key(p+ALT,data,size,"specialize",NULL,32,&spec);
    double start=now_ms();
#ifdef NM_ARCHIVE_BUILD
    bindings meta[PIPELINES]={0};
    for (unsigned i=0;ok && i<PIPELINES;i++)
        ok=compile(argv[2],data,size,i,p+i,meta+i,images+i*BYTES);
    printf("cold AIR -> ISA + bindings %.3f ms\n",now_ms()-start);
    if (ok) ok=nm_archive_write(argv[1],p,PIPELINES);
#else
    nm_archive a={0};
    ok=ok && nm_archive_read(argv[1],&a) && a.count==PIPELINES;
    for (unsigned i=0;ok && i<PIPELINES;i++)
        ok=restore(nm_archive_find(&a,p[i].key),i,images+i*BYTES);
    nm_archive_close(&a);
    printf("archive read + verify + restore %.3f ms\n",now_ms()-start);
    scene test={.verify=verify,.draws=1};
    for (current=0;ok && current<PIPELINES;current++) {
        uint8_t *image=images+current*BYTES;
        for (unsigned j=0;j<SIDE*SIDE;j++) ((uint32_t *)(image+RT))[j]=SENTINEL;
        if (current==ADD) {
            float *input=(float *)(image+TEX);
            for (unsigned j=0;j<N;j++) { input[j]=j; input[N+j]=2*j+1; }
        }
        ok=!submit(image,false,false,&test,current!=PIPE_TRI);
    }
#endif
    free(images);
    return !ok || !audit_passed(audit_loaded_images());
}
