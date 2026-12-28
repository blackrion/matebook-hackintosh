// SPDX-License-Identifier: MIT
#define NM_GENERIC
#include "../xe_submit/generic_encoder.h"
#include "../xe_submit/surface_submit.h"
#include "../xe_submit/decode_stage.h"

static uint32_t background(bool tiled) { (void)tiled; return 0x00002000; }
static bool pixels(unsigned rt,const uint32_t *data,const float *unused) {
    (void)unused;
    unsigned bad=0;
    for (unsigned i=0;i<65536;i++) {
        unsigned x=i%256;
        const uint32_t expected[]={0x40001000u|((x<128 ? 32u : 64u)<<16),
            (32u+(x<128 ? 128u : 64u))<<8,0xff000040u,0xffbfbfbfu};
        if (data[i]!=expected[rt] && bad++<3)
            fprintf(stderr,"%u: %08x expected %08x\n",i,data[i],expected[rt]);
    }
    printf("RT%u %u/65536 exact\n",rt,65536-bad);
    return !bad;
}

static bool states(const uint32_t *dw,size_t n) {
    const uint32_t *s=dw+(STATE+SAMPLER)/4, *blend=dw+(STATE+BLEND)/4+1;
    const float border[]={.25f,0,0,1};
    if (((s[3]>>6)&7)!=0 || ((s[7]>>6)&7)!=1 || ((s[11]>>6)&7)!=4 ||
        s[10]!=0x2880 || memcmp(dw+0x5880/4,border,sizeof(border)) ||
        ((s[13]>>1)&7)!=4 || ((s[12]>>14)&63)!=9) return false;
    const unsigned src[]={3,1,1,1},dst[]={19,1,17,1};
    for (unsigned i=0;i<4;i++) {
        unsigned op=i==3 ? 4 : 0;
        uint32_t expected=((uint32_t)(i!=2)<<31)|(src[i]<<26)|(dst[i]<<21)|
            (op<<18)|(src[i]<<13)|(dst[i]<<8)|(op<<5);
        if (blend[i*2]!=expected) return false;
    }
    size_t j=0;
    while (j<n && dw[j]!=0x61010014) j++;
    if (n-j<22 || dw[j+13]!=0x3001) return false;
    while (j<n && dw[j]!=0x7809000f) j++;
    if (n-j<17) return false;
    const unsigned formats[]={133,199,208,132,1,2,64,0};
    for (unsigned i=0;i<8;i++)
        if (dw[j+1+2*i]!=((i<<26)|(1<<25)|(formats[i]<<16))) return false;
    return true;
}

// Independent DWORD oracle for GFX125. No extended draw-ID parameters.
static bool packets(const uint32_t *dw,size_t n,unsigned width,bool indirect) {
    size_t j=0;
    while (j<n && dw[j]!=0x780a0003) j++;
    uint32_t expected[32]={0x780a0003,2|(width<<7),BASE+INDEX_OFFSET,0,(indirect ? 7 : 6)*width};
    unsigned k=5;
    if (indirect) {
        const unsigned regs[]={0x434,0x438,0x430,0x43c,0x440};
        for (unsigned i=0;i<5;i++) {
            expected[k++]=0x14880002;
            expected[k++]=regs[i];
            const unsigned offsets[]={0,4,8,16,12};
            expected[k++]=BASE+0x6000+offsets[i];
            expected[k++]=0;
        }
    }
    expected[k++]=indirect ? 0x7b000405 : 0x7b000005;
    expected[k++]=0x104;
    expected[k++]=indirect ? 0 : 6;
    k++;
    expected[k++]=indirect ? 0 : 1;
    k+=2;
    if (n-j<k) return false;
    for (unsigned i=0;i<k;i++) if (dw[j+i]!=expected[i]) {
        fprintf(stderr,"DW%u %08x expected %08x\n",i,dw[j+i],expected[i]);
        return false;
    }
    printf("U%u %s %u/%u DWORDs\n",8*width,indirect ? "indirect" : "direct",k,k);
    return true;
}

int main(int argc,char **argv) {
    if (argc!=3 || !getenv("NM_TEST_TAG")) return 1;
    bool live=!strcmp(argv[1],"--live");
    if (live ? !getenv("NM_COUNTER_BASE") : strcmp(argv[1],"--offline")) return 1;
    nm_va vm={0};
    nm_pipeline p={0};
    nm_air_module_t m[2]={0};
    nm_bindings b={.vm=&vm,.vertices=6,.independent_blend=true,
        .targets={{true,NM_SRC_ALPHA,NM_INV_SRC_ALPHA,NM_ADD},{true,NM_ONE,NM_ONE,NM_ADD},
                  {false,NM_ONE,NM_ZERO,NM_ADD},{true,NM_ONE,NM_ONE,NM_MAX}}};
    b.viewport=b.scissor=(nm_rect){0,0,256,256};
    nm_vertex_layout attrs[16]={{0,0,8,2,NM_FLOAT},{1,0,4,4,NM_UNORM8},{2,0,4,2,NM_HALF},
        {3,0,8,4,NM_HALF},{4,0,16,4,NM_INT4},{5,0,16,4,NM_UINT4},{6,0,12,3,NM_FLOAT},{7,0,16,4,NM_FLOAT}};
    uint8_t *mem=calloc(1,RT);
    nm_range data;
    int result=1;
    if (!mem || nm_va_init(&vm,BASE,RT+4*RT_BYTES) || nm_va_alloc(&vm,RT-0x6000,4096,&data)) goto done;
    for (unsigned i=0;i<2;i++) {
        char name[128];
        snprintf(name,sizeof(name),"%s%s",getenv("NM_TEST_TAG"),i ? "filters" : "streams");
        if (!decode_stage(argv[2],name,m+i,NULL)) goto done;
    }
    attrs[3].stride=7;
    if (nm_link_at(&p,m,m+1,attrs,false,false,0,&vm)!=NM_LAYOUT) goto done;
    attrs[3].stride=8;
    nm_status status=nm_link_at(&p,m,m+1,attrs,false,false,0,&vm);
    if (status) { fprintf(stderr,"link %d\n",status); goto done; }
    for (unsigned i=0;i<8;i++) b.stages[0].buffers[i]=(nm_range){BASE+0x8000+i*256,256};
    for (unsigned i=0;i<4;i++) {
        nm_range target;
        if (nm_va_alloc(&vm,RT_BYTES,4096,&target)) goto done;
        b.color_attachments[i]=(nm_image){target,256,256,1024,NM_BGRA8,false,0,false};
        float pos[]={i&1 ? 1.f : -1.f,i&2 ? -1.f : 1.f};
        memcpy(mem+0x8000+8*i,pos,8);
        mem[0x8100+4*i]=255;
        ((uint16_t *)(mem+0x8200))[2*i]=0x3800;
        ((uint16_t *)(mem+0x8300))[4*i]=0x3800;
        ((int32_t *)(mem+0x8400))[4*i]=-4;
        ((uint32_t *)(mem+0x8500))[4*i]=1;
        ((float *)(mem+0x8600))[3*i]=1;
        ((float *)(mem+0x8700))[4*i]=1;
    }
    nm_resources *f=b.stages+1;
    f->textures[0]=(nm_image){{BASE+0x70000,RT_BYTES},256,256,1024,NM_RGBA8,false,0,false};
    f->textures[1]=(nm_image){{BASE+0xb0000,RT_BYTES},256,256,1024,NM_R32F,false,0,false};
    for (unsigned i=0;i<65536;i++) {
        ((uint32_t *)(mem+0x70000))[i]=i%256<128 ? 64 : 128;
        ((float *)(mem+0xb0000))[i]=i%256<128 && i/256<128 ? .25f : .75f;
    }
    f->samplers[0]=f->samplers[1]=f->samplers[2]=NM_NEAREST;
    f->samplers[3]=NM_LINEAR;
    f->sampler_state[0].x=NM_REPEAT;
    f->sampler_state[1].x=NM_MIRROR_REPEAT;
    f->sampler_state[2]=(nm_sampler){.x=NM_BORDER,.border={.25f,0,0,1}};
    f->sampler_state[3].compare=NM_LESS;
    uint32_t args[]={6,1,1,0,0};
    memcpy(mem+0x6000,args,sizeof(args));
    for (unsigned width=2;width<=4;width+=2) for (unsigned indirect=0;indirect<2;indirect++) {
        const unsigned indices[]={0,1,2,2,1,3};
        for (unsigned i=0;i<6;i++) memcpy(mem+INDEX_OFFSET+width*(i+indirect),indices+i,width);
        b.index_type=width==2 ? NM_U16 : NM_U32;
        b.indices=(nm_range){BASE+INDEX_OFFSET,(6+indirect)*width};
        b.indirect=indirect ? (nm_range){BASE+0x6000,20} : (nm_range){0};
        size_t bytes=0;
        nm_bindings bad=b;
        bad.targets[1].op=NM_MAX+1;
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_INVALID || bytes) goto done;
        bad=b;
        bad.stages[1].sampler_state[3].compare=NM_ALWAYS+1;
        if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_INVALID || bytes) goto done;
        if (indirect) {
            bad=b;
            bad.indirect.bytes=19;
            if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
            bad=b;
            bad.indices.va++;
            if (nm_encode(&p,&bad,mem,RT,&bytes)!=NM_RANGE || bytes) goto done;
        }
        status=nm_encode(&p,&b,mem,RT,&bytes);
        if (status || !states((uint32_t *)mem,bytes/4) || !packets((uint32_t *)mem,bytes/4,width,indirect)) {
            fprintf(stderr,"encode %d\n",status); goto done;
        }
        scene sc={.background=background,.verify_four=pixels,.draws=1};
        if (live && submit(mem,true,false,&sc,false)) goto done;
    }
    result=!audit_passed(audit_loaded_images());
done:
    nm_pipeline_free(&p);
    for (unsigned i=0;i<2;i++) nm_air_module_dispose(m+i);
    nm_va_destroy(&vm);
    free(mem);
    return result;
}
