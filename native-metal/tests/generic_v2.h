// SPDX-License-Identifier: MIT
#pragma once

static bool verify_four(unsigned rt,const uint32_t *pixels,const float *z) {
    unsigned bad=0;
    for (unsigned i=0;i<65536;i++) {
        unsigned x=i%256,y=i/256;
        const uint32_t colors[]={0xff204080,0xff80ff20,
            0xff000000u | ((x>=128)<<16) * 255u | (((x&127)>=64)<<8)*255u | (y>=128)*255u,
            0xff40ff80};
        if ((pixels[i]!=colors[rt] || z[tile4_index(x,y)]!=.25f) && bad++<3)
            fprintf(stderr,"RT%u (%u,%u) %08x want %08x depth %f\n",rt,x,y,pixels[i],colors[rt],z[tile4_index(x,y)]);
    }
    printf("RT%u and D32 %u/65536 exact\n",rt,65536-bad);
    return !bad;
}

static bool allocator_test(void) {
    nm_va vm={0};
    nm_range a[64],hole;
    bool ok=false;
    if (nm_va_init(&vm,UINT64_MAX-4095,65536)!=NM_RANGE ||
        nm_va_init(&vm,0x100000000ull,0x6000+64*4096)) goto done;
    for (unsigned i=0;i<64;i++)
        if (nm_va_alloc(&vm,1,4096,a+i) || a[i].va!=vm.base+0x6000+i*4096) goto done;
    if (nm_va_alloc(&vm,1,4096,&hole)!=NM_RANGE || nm_va_free(&vm,a[23]) ||
        nm_va_free(&vm,a[23])!=NM_RANGE || nm_va_alloc(&vm,UINT64_MAX,4096,&hole)!=NM_RANGE ||
        nm_va_alloc(&vm,4096,4096,&hole) || hole.va!=a[23].va) goto done;
    ok=true;
done:
    nm_va_destroy(&vm);
    return ok;
}

static bool prepare_vm(nm_bindings *b,nm_va *vm) {
    bool wide=test==WIDE || test==EIGHT;
    unsigned count=wide ? 4 : test==DEPTH ? 2 : 1;
    if (nm_va_init(vm,BASE,RT+count*RT_BYTES)) return false;
    b->vm=vm;
    nm_range data;
    if (nm_va_alloc(vm,RT-0x6000,4096,&data)) return false;
    for (unsigned i=0;i<count;i++) {
        nm_range rt;
        if (nm_va_alloc(vm,RT_BYTES,4096,&rt)) return false;
        b->color_attachments[i]=(nm_image){rt,256,256,1024,NM_BGRA8,false,0,false};
    }
    return true;
}

static void prepare_v2(uint8_t *mem,nm_bindings *b) {
    bool wide=test==WIDE || test==EIGHT;
    b->viewport=b->scissor=(nm_rect){0,0,256,256};
    b->indirect=(nm_range){b->vm->live[0].va,20};
    if (wide) {
        nm_resources *v=b->stages;
        v->textures[2]=image(0x70000,NM_RGBA8,false);
        v->samplers[1]=NM_NEAREST;
        for (unsigned i=0;i<65536;i++) {
            ((uint32_t *)(mem+0x70000))[i]=0xff804020;
            ((float *)(mem+Z_OFFSET))[i]=1;
        }
        b->depth=(nm_range){BASE+Z_OFFSET,RT_BYTES};
        b->depth_test=b->depth_write=true;
        b->depth_compare=NM_LESS;
        b->stencil=(nm_range){BASE+0x120000,65536};
        b->stencil_reference=37;
        memset(mem+0x120000,37,65536);
        b->vertices=6;
        b->instances=2;
        b->index_type=test==WIDE ? NM_U16 : NM_U32;
        b->indices=(nm_range){BASE+INDEX_OFFSET,24};
        uint32_t indices[]={0,1,2,2,1,3};
        for (unsigned i=0;i<6;i++) {
            if (test==WIDE) ((uint16_t *)(mem+INDEX_OFFSET))[i]=indices[i];
            else ((uint32_t *)(mem+INDEX_OFFSET))[i]=indices[i];
        }
        b->indirect=(nm_range){0};
    } else if (test==REDUCE || test==MAX_SLM) {
        b->stages[2].buffers[7]=b->color_attachments[0].memory;
        b->groups[0]=4096;b->groups[1]=b->groups[2]=1;
        memcpy(mem+0x6000,b->groups,12);
    } else {
        b->vertices=4;b->strip=true;
        uint32_t args[]={4,1,0,0};
        memcpy(mem+0x6000,args,sizeof(args));
        nm_resources *f=b->stages+1;
        f->samplers[0]=NM_NEAREST;
        for (unsigned j=0;j<3;j++) {
            unsigned layers=j==2 ? 6 : 4,offset=0x10000+j*0x20000;
            f->textures[j]=(nm_image){{BASE+offset,16384*layers},64,64,256,NM_RGBA8,false,layers,false};
            for (unsigned i=0;i<4096*layers;i++)
                ((uint32_t *)(mem+offset))[i]=(1+i/4096)<<(8*j);
        }
    }
}

// Relocate all control pages above 4 GiB and allocate four full panel surfaces.
static bool full_panel(const nm_air_module_t *m,uint8_t *mem) {
    nm_va vm={0};
    nm_pipeline p={0};
    nm_bindings b={.vm=&vm,.vertices=6,.instances=2};
    size_t bytes=0;
    bool ok=false;
    const unsigned w=2880,h=1920;
    if (nm_va_init(&vm,1ull<<32,128ull<<20) ||
        nm_link_at(&p,m,m+1,NULL,true,true,0,&vm)) goto done;
    b.viewport=b.scissor=(nm_rect){0,0,w,h};
    b.stages[0].samplers[1]=NM_NEAREST;
    b.stages[0].textures[2]=image(0,NM_RGBA8,false);
    if (nm_va_alloc(&vm,RT_BYTES,4096,&b.stages[0].textures[2].memory) ||
        nm_va_alloc(&vm,24ull<<20,1<<20,&b.depth) ||
        nm_va_alloc(&vm,6ull<<20,1<<20,&b.stencil)) goto done;
    for (unsigned i=0;i<4;i++) {
        nm_image *rt=b.color_attachments+i;
        *rt=(nm_image){.width=w,.height=h,.pitch=w*4};
        if (nm_va_alloc(&vm,w*h*4,4096,&rt->memory)) goto done;
    }
    if (nm_encode(&p,&b,mem,0x6000,&bytes) || !bytes) goto done;
    nm_range old=b.color_attachments[3].memory;
    b.color_attachments[3].memory=b.color_attachments[0].memory;
    if (nm_encode(&p,&b,mem,0x6000,&bytes)!=NM_LAYOUT || bytes) goto done;
    b.color_attachments[3].memory=old;
    if (nm_va_free(&vm,old) || nm_encode(&p,&b,mem,0x6000,&bytes)!=NM_RANGE || bytes) goto done;
    ok=true;
done:
    nm_pipeline_free(&p);
    nm_va_destroy(&vm);
    return ok;
}
