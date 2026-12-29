// SPDX-License-Identifier: MIT
#define NM_GENERIC
#include "../air/read_file.h"
#include "../xe_submit/generic_encoder.h"
#include "../xe_submit/surface_submit.h"
#include "../air/direct.h"

enum fixture { VECTOR, FUSE, BLENDED, DEPTH, SKY, QUARTZ, WIDE, EIGHT, REDUCE, MIXED, MAX_SLM };
static enum fixture test;
static uint32_t background(bool tiled) { (void)tiled; return test==BLENDED ? 0 : SENTINEL; }

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned bad=0;
    if (!surface || tiled) return false;
    for (unsigned i=0;i<65536;i++) {
        unsigned x=i%256,y=i/256;
        uint32_t want=0;
        switch (test) {
        case WIDE: case EIGHT: case MAX_SLM: return false;
        case MIXED: want=0xff000000|((1+x/64)<<16)|((1+y/64)<<8)|(1+x/128); break;
        case REDUCE: want=i<4096 ? 64*(i+7)+2016 : SENTINEL; break;
        case VECTOR:
            want=SENTINEL;
            if (i<4096) {
                float f=5*i+7;
                memcpy(&want,&f,4);
            }
            break;
        case FUSE: case QUARTZ: want=0xff000000|(x<<16)|(y<<8)|(x^y); break;
        case BLENDED: want=x>=37 && x<213 && y>=29 && y<197 ? 0x40808000 : 0; break;
        case DEPTH: want=x<121 ? 0xffff00ff : 0xffff0000; break;
        case SKY: want=0xffff8040; break;
        }
        if (pixels[i]!=want && bad++<3) fprintf(stderr,"%u,%u got %08x expected %08x\n",x,y,pixels[i],want);
    }
    printf("case %u %u/65536 exact%s\n",test,65536-bad,(test==VECTOR || test==REDUCE) && !bad ? " 4096/4096 max_err=0 + guards" : "");
    return !bad;
}

static bool verify_second(const uint32_t *pixels, const float *z) {
    unsigned bad=0;
    for (unsigned i=0;i<65536;i++) {
        unsigned j=tile4_index(i%256,i/256);
        if (pixels[j]!=(i/256<87 ? 0xfffffc00u : 0xc00ffc00u) || z[j]!=.25f) bad++;
    }
    printf("Tile4 RGB10A2 and D32 %u/65536 exact\n",65536-bad);
    return !bad;
}

static nm_image image(unsigned offset, nm_format format, bool tile) {
    return (nm_image){{BASE+offset,RT_BYTES},256,256,1024,format,tile,0,false};
}

#include "generic_v2.h"

static void inputs(uint8_t *mem, nm_bindings *b, nm_vertex_layout *attrs) {
    nm_resources *v=b->stages,*f=v+1,*k=v+2;
    b->viewport=b->scissor=(nm_rect){0,0,256,256};
    b->vertices=4;
    b->strip=true;
    b->color_attachments[0]=image(RT,NM_BGRA8,false);
    b->groups[0]=8;b->groups[1]=256;b->groups[2]=1;
    enum { A=0x60000,B=0xa0000,U=0x8000,V=0x9000 };
    float *u=(float *)(mem+U);
    if (test==VECTOR) {
        k->buffers[2]=(nm_range){BASE+A,16384};
        k->buffers[7]=(nm_range){BASE+B,16384};
        k->buffers[13]=(nm_range){BASE+RT,16384};
        k->buffers[30]=(nm_range){BASE+U,8};
        u[0]=2;u[1]=7;
        for (unsigned i=0;i<4096;i++) {
            ((float *)(mem+A))[i]=i;
            ((float *)(mem+B))[i]=3*i;
        }
        b->groups[0]=128;b->groups[1]=1;
    } else if (test==FUSE || test==QUARTZ) {
        for (unsigned i=0;i<65536;i++) {
            unsigned x=i%256,y=i/256;
            ((uint32_t *)(mem+A))[i]=0xff000000|x|((x^y)<<16)|(test==QUARTZ ? y<<8 : 0);
            ((uint32_t *)(mem+B))[i]=y<<8;
        }
        if (test==QUARTZ) {
            f->buffers[0]=(nm_range){BASE+U,4096};
            f->textures[0]=image(A,NM_RGBA8,false);
        } else {
            k->textures[3]=image(A,NM_RGBA8,false);
            k->textures[7]=image(B,NM_RGBA8,false);
            k->textures[12]=image(RT,NM_BGRA8,false);
        }
    } else if (test==DEPTH) {
        b->vertices=6;b->strip=false;
        b->color_attachments[1]=image(RT+RT_BYTES,NM_RGB10A2,true);
        b->depth=(nm_range){BASE+Z_OFFSET,RT_BYTES};
        b->depth_test=b->depth_write=true;
        b->depth_compare=NM_LESS;
        for (unsigned i=0;i<65536;i++) ((float *)(mem+Z_OFFSET))[i]=1;
    } else {
        bool sky=test==SKY;
        attrs[0]=(nm_vertex_layout){4,0,16,4,NM_FLOAT};
        attrs[1]=(nm_vertex_layout){8,0,8,2,NM_FLOAT};
        v->buffers[4]=(nm_range){BASE+0x10000,64};
        v->buffers[8]=(nm_range){BASE+0x11000,32};
        for (unsigned i=0;i<4;i++) {
            float x=(int)(i&1)*2-1,y=(int)(i&2)-1;
            float wide[]={sky ? 1 : x,sky ? .5f : y,.25f,1};
            float narrow[]={sky ? x : (x+1)/2,sky ? y : (1-y)/2};
            memcpy(mem+0x10000+i*16,wide,16);
            memcpy(mem+0x11000+i*8,narrow,8);
        }
        if (sky) {
            v->buffers[1]=(nm_range){BASE+U,4096};
            u[0]=u[5]=u[15]=1;u[14]=.5f;
        } else {
            b->blend=true;b->scissor=(nm_rect){37,29,176,168};
            v->buffers[9]=(nm_range){BASE+U,16};
            f->buffers[9]=(nm_range){BASE+V,16};
            for (unsigned i=0;i<4;i++) u[i]=1;
            float tint[]={1,1,1,128.f/255};
            memcpy(mem+V,tint,16);
            f->textures[2]=image(A,NM_RGBA8,false);
            f->textures[5]=image(B,NM_RGBA8,false);
            f->samplers[1]=NM_NEAREST;
            for (unsigned i=0;i<65536;i++) {
                ((uint32_t *)(mem+A))[i]=255;
                ((uint32_t *)(mem+B))[i]=0xff00;
            }
        }
    }
}

// Inspect the encoded Gen12.5 WM state. The attachment and PSO remain fixed
// while each draw independently selects its depth comparison and write mask.
static bool verify_depth_packets(const nm_pipeline *p, nm_bindings b, uint8_t *mem) {
    const uint32_t *dw=(const uint32_t *)mem;
    for (unsigned variant=0;variant<=16;variant++) {
        b.depth_test=variant<16;
        b.depth_write=variant&1;
        b.depth_compare=(nm_compare)((variant>>1)&7);
        size_t bytes=0;
        if (nm_encode(p,&b,mem,RT,&bytes)!=NM_OK || bytes>VS_OFFSET) return false;
        // Metal NEVER..ALWAYS map to 1..7,0 in bits [7:5].
        unsigned compare=((unsigned)b.depth_compare+1)&7;
        unsigned want=b.depth_test ? (compare<<5)|2u|b.depth_write : 0;
        unsigned matches=0;
        for (size_t i=0;i+3<bytes/4;i++) if (dw[i]==0x784e0002u) {
            if ((dw[i+1]&0xe3u)!=want) return false;
            matches++;
        }
        if (matches!=1) return false;
    }
    puts("D32 WM compare/write and disabled state: 17/17");
    return true;
}

static bool verify_group_packets(const nm_air_module_t *entry, nm_bindings b, uint8_t *mem) {
    static const unsigned shapes[][3]={{8,8,1},{4,4,4},{1,8,8}};
    for (unsigned v=0;v<sizeof(shapes)/sizeof(*shapes);v++) {
        const unsigned *shape=shapes[v];
        nm_air_module_t kernel=*entry;
        kernel.workgroup_height=shape[1];
        kernel.workgroup_depth=shape[2];
        nm_pipeline p={0};
        size_t bytes=0;
        bool ok=nm_link_at(&p,&kernel,NULL,NULL,false,false,64,b.vm)==NM_OK;
        for (unsigned i=0;i<3;i++) {
            b.groups[i]=i+2;
            ok=ok && p.reflection.local[i]==shape[i] && p.cs.local_size[i]==shape[i];
        }
        ok=ok && nm_encode(&p,&b,mem,RT,&bytes)==NM_OK && bytes<=VS_OFFSET;
        const uint32_t *dw=(const uint32_t *)mem;
        unsigned matches=0;
        for (size_t i=0;ok && i+9<bytes/4;i++) if ((dw[i]>>16)==0x7208u) {
            for (unsigned axis=0;axis<3;axis++) {
                unsigned local=((dw[i+6]>>(10*axis))&1023)+1;
                ok=ok && local==shape[axis] && dw[i+7+axis]==b.groups[axis];
            }
            matches++;
        }
        nm_pipeline_free(&p);
        if (!ok || matches!=1) return false;
    }
    puts("Compute XYZ threadgroup shapes and walkers: 3/3");
    return true;
}

static int run(const char *path, const char *first, const char *second, bool offline) {
    size_t len;
    uint8_t *data = nm_read_file(path, SIZE_MAX, &len);
    if (!data) return 1;
    uint8_t *mem = calloc(1,RT);
    nm_metallib_t lib={0};
    nm_air_module_t m[2]={0};
    nm_pipeline p={0};
    nm_vertex_layout attrs[16]={0};
    nm_bindings b={0};
    nm_va vm={0};
    char err[512]={0};
    int result=1;
    nm_status status=NM_INVALID;
    const char *tag=test!=SKY && test!=QUARTZ ? getenv("NM_TEST_TAG") : "";
    if (!tag) tag="";
    printf("fixture %u %s%s\n",test,tag,first);
    if (!mem || !direct(data,len,&lib)) goto done;
    size_t index[2]={SIZE_MAX,SIZE_MAX};
    for (unsigned i=0;i<1u+!!second;i++) {
        char entry[128];
        if (snprintf(entry,sizeof(entry),"%s%s",tag,i ? second : first)>=(int)sizeof(entry)) goto done;
        const nm_metallib_fn_t *fn=nm_metallib_find(&lib,entry);
        if (!fn) goto done;
        index[i]=fn-lib.functions;
        if ((test==VECTOR || test==FUSE || test>=WIDE) && !nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,m+i,err,sizeof(err))) goto done;
    }
    if (!prepare_vm(&b,&vm)) goto done;
    if (test>=WIDE) prepare_v2(mem,&b);
    else inputs(mem,&b,attrs);
    if (test==VECTOR) {
        if (!m->arg_count) goto done;
        if (nm_link_library(&p,data,len,SIZE_MAX,SIZE_MAX,NULL,false,false,32)!=NM_SLOT) goto done;
        if (nm_link(&p,m,NULL,NULL,false,false,65)!=NM_RANGE) goto done;
        unsigned save=m->args[0].buffer_index;
        m->args[0].buffer_index=31;
        if (nm_link(&p,m,NULL,NULL,false,false,32)!=NM_SLOT) goto done;
        m->args[0].buffer_index=save;
    }
    if ((test==VECTOR || test==FUSE) && !verify_group_packets(m,b,mem)) goto done;
    bool wide=test==WIDE || test==EIGHT;
    nm_func_const_t fc={3,NM_FC_U32,{7}};
    nm_specialization spec={&fc,1};
    if (test==REDUCE || test==MAX_SLM) {
        if (nm_link_at(&p,m,NULL,NULL,false,false,64,&vm)!=NM_MISSING) goto done;
        m->specialization=&spec;
    }
    if (test==WIDE && !full_panel(m,mem)) goto done;
    if (wide) {
        nm_air_module_t bad=m[1];
        bad.color_count=5;
        if (nm_link(&p,m,&bad,NULL,true,true,0)!=NM_UNSUPPORTED) goto done;
        bad=m[0];bad.varying_count=17;
        if (nm_link(&p,&bad,m+1,NULL,true,true,0)!=NM_UNSUPPORTED) goto done;
    }
    if (test>=WIDE) status=nm_link_at(&p,m,second ? m+1 : NULL,NULL,wide,wide,64,&vm);
    else status=nm_link_library(&p,data,len,index[0],index[1],attrs,test==DEPTH,false,32);
    if (status) goto done;
    size_t bytes=0;
    const nm_pipeline_reflection *r=&p.reflection;
    if (second) {
        printf("FS %u bytes SIMD %u/%u/%u active=%u flat=%x\n",p.graphics.fs.base.program_size,
            p.graphics.fs.dispatch_8,p.graphics.fs.dispatch_16,p.graphics.fs.dispatch_32,
            p.graphics.fs.num_varying_inputs,p.graphics.fs.flat_inputs);
    }
    if (wide && (r->colors!=4 || !r->flat_mask || !p.graphics.fs.flat_inputs ||
        p.graphics.fs.num_varying_inputs!=(test==WIDE ? 6 : 8))) goto done;
    if (wide) {
        nm_bindings bad=b;
        bad.indirect=(nm_range){BASE+0x6000,16};
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
        bad.indirect.bytes=20;
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_UNSUPPORTED || bytes) goto done;
        bad=b;bad.indices.bytes=4;
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
        bad=b;bad.stages[0].samplers[1]=NM_UNBOUND;
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_MISSING || bytes) goto done;
    }
    if (test==REDUCE || test==MAX_SLM) {
        printf("SLM %u bytes, barrier %d\n",r->slm,p.cs.uses_barrier);
        if (r->slm!=(test==REDUCE ? 8192u : 32768u) || !p.cs.uses_barrier) goto done;
        nm_bindings bad=b;
        bad.indirect.bytes=8;
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
    }
    if (test==VECTOR) {
        const nm_buffer_info *layout=r->stages[2].buffers;
        if (layout[2].access!=NM_READ || layout[13].access!=NM_RW ||
            layout[30].access!=NM_CONSTANT || layout[30].size!=8 || !r->simd || r->max_threads!=64 || r->local[0]!=32) goto done;
        nm_bindings invalid=b;
        invalid.stages[2].buffers[30].bytes=7;
        if (nm_encode(&p,&invalid,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
        invalid=b;
        invalid.stages[2].buffers[2].va=UINT64_MAX-3;
        if (nm_encode(&p,&invalid,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
        if (nm_encode(&p,&b,NULL,RT,&bytes)!=NM_INVALID || bytes) goto done;
        invalid=b;
        invalid.groups[0]=0;
        if (nm_encode(&p,&invalid,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
    }
    if (test==FUSE && (r->stages[2].textures[12].access!=NM_WRITE ||
        r->stages[2].textures[12].bti!=13 || r->stages[2].table_count!=14)) goto done;
    if (test==DEPTH && (!r->early_fragment_tests || !r->depth || r->colors!=2)) goto done;
    if (r->depth && !verify_depth_packets(&p,b,mem)) goto done;
    if (test==BLENDED) {
        nm_bindings past=b;
        past.first_vertex=1;
        if (nm_encode(&p,&past,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
        past.first_vertex=UINT32_MAX;
        if (nm_encode(&p,&past,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
    }
    if (test==BLENDED && (r->attribute_mask!=3 || r->stages[1].sampler_mask!=2 ||
        r->stages[1].textures[5].bti!=6 || !r->stages[1].textures[5].sampled)) goto done;
    if (test==VECTOR || test==FUSE || test==BLENDED) {
        nm_bindings missing=b;
        if (test==VECTOR) missing.stages[2].buffers[30].va=0;
        if (test==FUSE) missing.stages[2].textures[7].memory.va=0;
        if (test==BLENDED) missing.stages[1].samplers[1]=0;
        if (nm_encode(&p,&missing,mem,RT,&bytes)!=NM_MISSING || bytes) goto done;
    }
    status=nm_encode(&p,&b,mem,RT,&bytes);
    if (status || !bytes || bytes>VS_OFFSET) goto done;
    scene sc={.background=background,.verify=verify,.draws=1,
              .verify_mrt=test==DEPTH ? verify_second : NULL,.tiled_second=test==DEPTH};
    if (wide) sc.verify_four=verify_four;
    result=offline ? 0 : submit(mem,true,false,&sc,!second);
done:
    if (result) fprintf(stderr,"fixture %u failed status=%d %s\n",test,status,err);
    nm_va_destroy(&vm);
    nm_pipeline_free(&p);
    for (unsigned i=0;i<2;i++) nm_air_module_dispose(m+i);
    nm_metallib_dispose(&lib);
    free(mem);free(data);
    return result;
}

int main(int argc,char **argv) {
    if (argc!=5) return 1;
    bool offline=!strcmp(argv[1],"--offline");
    if (!offline && strcmp(argv[1],"--live")) return 1;
    nm_air_module_t broken={0};
    char error[128];
    if (nm_air_bc_decode((const uint8_t *)"bad!",4,"",&broken,error,sizeof(error))) return 1;
    const char *entries[][2]={{"weighted",NULL},{"channels",NULL},{"project","overlay"},
        {"planes","split"},{"SimpleColorVertex","SimpleColorFragment"},{"read_surf_vert","read_surf_frag"},
        {"fetch","shade"},{"fetch8","shade8"},{"reduce",NULL},{"cover","mixed"},{"reduce32",NULL}};
    enum fixture last=QUARTZ;
#ifdef NM_GENERIC_V2
    last=offline ? MAX_SLM : MIXED;
#endif
    if (!allocator_test()) return 1;
    for (test=VECTOR;test<=last;test++)
        if (run(argv[test==SKY ? 2 : test==QUARTZ ? 3 : 4],entries[test][0],entries[test][1],offline)) return 1;
    return !audit_passed(audit_loaded_images());
}
