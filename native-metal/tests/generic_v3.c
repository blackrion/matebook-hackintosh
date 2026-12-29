// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NM_GENERIC
#include "../xe_submit/generic_encoder.h"
#include "../xe_submit/surface_layout.h"
#include "../xe_submit/decode_stage.h"
#ifndef NM_OLED
#include "../xe_submit/yuv_layout.h"
#endif

static bool encode(const char *lib,const char *vs,const char *fs,nm_bindings *b,uint8_t *mem) {
    nm_pipeline p={0};
    nm_air_module_t m[2]={0};
    size_t bytes=0;
    bool ms=b->color_attachments[0].msaa4;
    bool ok=true;
    for (unsigned i=0;i<2 && ok;i++) {
        const char *name=i ? fs : vs;
        ok=decode_stage(lib,name,m+i,NULL);
    }
    if (ok) ok=!(ms ? nm_link_msaa4(&p,m,m+1,NULL,b->vm) :
                     nm_link_at(&p,m,m+1,NULL,false,false,0,b->vm));
    if (ok) {
        nm_bindings bad=*b;
        bad.color_attachments[0].pitch--;
        ok=nm_encode(&p,&bad,mem,RT,&bytes)==NM_LAYOUT && !bytes;
        bad=*b;
        bad.color_attachments[0].msaa4=!ms;
        ok=ok && nm_encode(&p,&bad,mem,RT,&bytes)==NM_LAYOUT && !bytes;
        bad=*b;
        bad.color_attachments[0].memory.bytes--;
        ok=ok && nm_encode(&p,&bad,mem,RT,&bytes)==NM_LAYOUT && !bytes;
        bad=*b;
        if (ms) bad.color_attachments[0].tile4=true;
        else bad.color_attachments[0].format=(nm_format)-1;
        ok=ok && nm_encode(&p,&bad,mem,RT,&bytes)==NM_LAYOUT && !bytes;
    }
    if (ok) {
        nm_status status=nm_encode(&p,b,mem,RT,&bytes);
        ok=!status && bytes && bytes<=VS_OFFSET;
        printf("%s -> %s status=%u bytes=%zu\n",vs,fs,status,bytes);
    }
    nm_pipeline_free(&p);
    for (unsigned i=0;i<2;i++) nm_air_module_dispose(m+i);
    return ok;
}

static bool run(const char *lib,nm_format format,bool control,bool ms) {
    nm_va vm={0};
    nm_bindings b={.vm=&vm,.vertices=4,.strip=true};
    b.viewport=b.scissor=(nm_rect){0,0,SIDE,RT_HEIGHT};
    uint8_t *mem=calloc(1,RT),*second=calloc(1,RT);
    bool ok=false;
    nm_range data;
    if (!mem || !second || nm_va_init(&vm,(1ull<<32)+(1<<20)-Z_OFFSET,128ull<<20) ||
        nm_va_alloc(&vm,RT-0x6000,4096,&data)) goto done;
    nm_image out={.width=SIDE,.height=RT_HEIGHT,.pitch=SIDE*4,.format=NM_BGRA8};
    if (nm_va_alloc(&vm,RT_BYTES,1<<20,&out.memory)) goto done;
    nm_resources *f=b.stages+1;
#ifdef NM_OLED
    if (format!=NM_RGB10A2 || ms || control) goto done;
    out.format=format;
    out.tile4=true;
    b.color_attachments[0]=out;
    for (unsigned i=0;i<2;i++) {
        nm_image layer=out;
        layer.tile4=false;
        if (nm_va_alloc(&vm,RT_BYTES,1<<20,&layer.memory)) goto done;
        f->textures[i]=layer;
    }
    f->samplers[0]=NM_NEAREST;
    if (!encode(lib,"yuv_vs","yuv_fs",&b,mem)) goto done;
#else
    if (format==NM_R8 || format==NM_R16) {
        bool ten=format==NM_R16;
        nm_range input;
        if (nm_va_alloc(&vm,RT_BYTES,4096,&input)) goto done;
        b.color_attachments[0]=out;
        for (unsigned i=0;i<2;i++) {
            unsigned off=i ? chroma_offset(ten) : 0;
            f->textures[i]=(nm_image){.memory={input.va+off,i ? input.bytes-off : chroma_offset(ten)},
                .width=VIDEO_W>>i,.height=VIDEO_H>>i,.pitch=yuv_pitch(ten,i),
                .format=i ? (ten ? NM_RG16 : NM_RG8) : format};
        }
        f->samplers[0]=NM_NEAREST;
        if (!encode(lib,"yuv_vs",ten ? "p010_fs" : "yuv_fs",&b,mem)) goto done;
    } else {
        unsigned pitch=(format==NM_RGBA16F || format==NM_RG32F) ? 2048 : 1024;
        nm_image tmp={.memory={vm.base+Z_OFFSET,pitch*256*(ms ? 4 : 1)},
                      .width=256,.height=256,.pitch=pitch,.format=format,.msaa4=ms};
        b.color_attachments[0]=tmp;
        if (ms) {
            b.vertices=3;
            b.strip=false;
            for (unsigned i=0;i<tmp.memory.bytes/4;i++) ((uint32_t *)(mem+Z_OFFSET))[i]=0xff000000;
        }
        if (!encode(lib,ms ? "edge_vs" : "resolve_vs",ms ? "edge_fs" : "paint",&b,mem)) goto done;
        b.vertices=4;
        b.strip=true;
        b.color_attachments[0]=out;
        if (control) tmp.format=NM_BGRA8;
        f->textures[ms ? 0 : 5]=tmp;
        if (!ms) f->samplers[2]=NM_NEAREST;
        if (!encode(lib,"resolve_vs",ms ? "resolve_fs" : "unpack",&b,second)) goto done;
    }
#endif
    ok=true;
done:
    nm_va_destroy(&vm);
    free(mem);
    free(second);
    return ok;
}

int main(int argc,char **argv) {
    if (argc!=3) return 1;
    if (strcmp(argv[1],"--offline")) return 1;
#ifdef NM_OLED
    if (!run(argv[2],NM_RGB10A2,false,false)) return 1;
#else
    const nm_format formats[]={NM_BGRA8_SRGB,NM_BGRA8_SRGB,NM_RG11B10F,NM_RGBA16F,
                              NM_R32F,NM_RG32F,NM_R8,NM_R16,NM_BGRA8};
    const char *names[]={"sRGB","sRGB linear control","RG11B10F","RGBA16F","R32F","RG32F","NV12","P010","MSAA4"};
    for (unsigned i=0;i<sizeof(formats)/sizeof(*formats);i++) {
        puts(names[i]);
        if (!run(argv[2],formats[i],i==1,formats[i]==NM_BGRA8)) return 1;
    }
#endif
    return 0;
}
