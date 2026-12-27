// SPDX-License-Identifier: MIT
#include "compute_batch.h"
#include "surface_submit.h"
#include "../compiler/isa_cache.h"
#include <CommonCrypto/CommonDigest.h>

static bool use_alt;
static bool verify(const uint32_t *pixels, bool io, bool tiled) {
    unsigned errors = 0;
    for (unsigned i=0; i<SIDE*SIDE; i++) {
        float want = use_alt ? (i ^ 341u)*0.5f - 7.f : i*2.f;
        uint32_t bits;
        memcpy(&bits,&want,4);
        if (pixels[i] != bits && errors++ < 4)
            fprintf(stderr,"%u got %08x expected %08x\n",i,pixels[i],bits);
    }
    printf("FC alt=%d exact=%u/65536\n",use_alt,SIDE*SIDE-errors);
    return !io && !tiled && !errors;
}

static bool reject_invalid(nm_isa_cache *cache, const nm_metallib_fn_t *fn) {
    nm_func_const_t values[]={{0,NM_FC_BOOL,{0}},{1,NM_FC_U32,{1}},{27,NM_FC_U32,{1}}};
    nm_specialization spec={values,3};
    for (unsigned i=0; i<4; i++) {
        if (i==1) values[1].index=0; // duplicate index
        if (i==2) { values[1]=(nm_func_const_t){1,NM_FC_F32,{0}}; values[0].bits[0]=2; }
        if (i==3) { values[0].bits[0]=0; spec.count=2; } // missing required mask
        nm_intel_cs_binary_t bin={0};
        nm_isa_source src;
        char err[256]={0};
        bool accepted=nm_isa_get_specialized(&spec,cache,fn,32,&bin,&src,err,sizeof(err));
        nm_intel_cs_binary_dispose(&bin);
        if (accepted) return false;
    }
    puts("FC rejected type mismatch, duplicate, invalid bool and missing required index");
    return true;
}

int main(int argc, char **argv) {
    bool offline = argc==4 && !strcmp(argv[1],"--offline");
    if (argc!=3 && !offline) return 1;
    char err[256]={0};
    uint8_t data[65536], digest[2][32];
    FILE *fp=fopen(argv[argc-1],"rb");
    if (!fp) return 1;
    size_t size=fread(data,1,sizeof(data),fp);
    fclose(fp);
    nm_metallib_t lib={0};
    if (!nm_metallib_parse(data,size,&lib,err,sizeof(err))) { fprintf(stderr,"%s\n",err); return 1; }
    const nm_metallib_fn_t *fn=nm_metallib_find(&lib,"specialize");
    nm_isa_cache *cache=nm_isa_open(argv[argc-2]);
    uint8_t *image=calloc(1,BYTES);
    bool ok=cache && fn && image && reject_invalid(cache,fn);
    for (unsigned i=0; ok && i<5; i++) {
        use_alt = i==1 || i==4;
        nm_func_const_t values[]={{0,NM_FC_BOOL,{use_alt}},{1,NM_FC_F32,{use_alt?0x3f000000:0x40000000}},
            {9,NM_FC_I32,{(uint32_t)-7}},{27,NM_FC_U32,{i==2?13:341}}};
        if (!use_alt) values[2]=values[3];
        nm_specialization spec={values,use_alt?4u:3u};
        nm_intel_cs_binary_t bin={0};
        nm_isa_source src;
        if (i==4) {
            nm_isa_close(cache);
            cache=nm_isa_open(argv[argc-2]);
        }
        ok=nm_isa_get_specialized(&spec,cache,fn,32,&bin,&src,err,sizeof(err)) &&
            src==(i==4?NM_DISK:i==3?NM_MEMORY:NM_COMPILED) &&
            bin.validated && !bin.scratch_bytes && !bin.shared_bytes && bin.num_buffers==1 &&
            bin.uses_inline_data && !bin.push_size && bin.binary_size<=4096 && bin.prog_offset<bin.binary_size;
        if (ok) {
            unsigned char sha[32];
            CC_SHA256(bin.binary,bin.binary_size,sha);
            printf("alt=%u source=%u ISA=%u SHA256=",use_alt,src,bin.binary_size);
            for (unsigned j=0; j<32; j++) printf("%02x",sha[j]);
            puts("");
            if (i<2) memcpy(digest[i],sha,32);
            // A different mask must miss the cache but disappear from dead code.
            else ok=!memcmp(sha,digest[use_alt],32);
            if (i==1) ok=memcmp(digest[0],digest[1],32)!=0;
            if (ok && i<2) {
                memset(image+RT,0xff,RT_BYTES);
                memcpy(image+VS_OFFSET,bin.binary,bin.binary_size);
                size_t bytes=emit_compute_batch((uint32_t *)image,&bin,BASE+VS_OFFSET,BASE+RT,0,0,
                                                BASE+SYNC+8,SIDE*SIDE/32,1,0);
                scene test={.verify=verify,.draws=1};
                ok=bytes && bytes<=VS_OFFSET && (offline || !submit(image,false,false,&test,true));
            }
        }
        nm_intel_cs_binary_dispose(&bin);
    }
    if (!ok) fprintf(stderr,"FC failure %s\n",err);
    free(image);
    nm_isa_close(cache);
    nm_metallib_dispose(&lib);
    return !ok || !audit_passed(audit_loaded_images());
}
