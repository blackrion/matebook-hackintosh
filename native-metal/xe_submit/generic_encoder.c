// SPDX-License-Identifier: MIT
#define NM_GENERIC
#define GFX_VERx10 125
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "generic_encoder.h"
#include "compute_batch.h"
#include "render_setup.h"
#include "../air/direct.h"

enum { POINTERS = 0x5000, FIRST_DATA = 0x6000, STATES = 1024, CLIP_RECT = 768,
       VS_STATES = 2304, VS_SAMPLERS = 3584, VS_TABLE = 3840 };

nm_status nm_va_init(nm_va *vm, uint64_t base, uint64_t bytes) {
    if (!vm || !base || ((base|bytes)&4095) || bytes<FIRST_DATA ||
        base>=(1ull<<47) || bytes>(1ull<<47)-base) return NM_RANGE;
    *vm=(nm_va){.base=base,.end=base+bytes};
    return NM_OK;
}

void nm_va_destroy(nm_va *vm) {
    if (vm) { free(vm->live); *vm=(nm_va){0}; }
}

nm_status nm_va_alloc(nm_va *vm, uint64_t bytes, uint64_t alignment, nm_range *out) {
    if (!vm || !vm->base || !out || !bytes || bytes>UINT64_MAX-4095 ||
        alignment<4096 || alignment>(1ull<<47) || (alignment&(alignment-1))) return NM_RANGE;
    bytes=(bytes+4095)&~4095ull;
    uint64_t next=vm->base+FIRST_DATA;
    for (size_t i=0;i<=vm->count;i++) {
        uint64_t limit=i==vm->count ? vm->end : vm->live[i].va;
        uint64_t va=(next+alignment-1)&~(alignment-1);
        if (va<=limit && bytes<=limit-va) {
            if (vm->count==vm->capacity) {
                if (vm->capacity>SIZE_MAX/2/sizeof(nm_range)) return NM_RANGE;
                size_t cap=vm->capacity ? vm->capacity*2 : 16;
                nm_range *live=realloc(vm->live,cap*sizeof(*live));
                if (!live) return NM_RANGE;
                vm->live=live;
                vm->capacity=cap;
            }
            memmove(vm->live+i+1,vm->live+i,(vm->count-i)*sizeof(nm_range));
            vm->count++;
            *out=vm->live[i]=(nm_range){va,bytes};
            return NM_OK;
        }
        if (i<vm->count) next=limit+vm->live[i].bytes;
    }
    return NM_RANGE;
}

nm_status nm_va_free(nm_va *vm, nm_range range) {
    if (!vm) return NM_INVALID;
    for (size_t i=0;i<vm->count;i++) {
        if (vm->live[i].va!=range.va || vm->live[i].bytes!=range.bytes) continue;
        vm->count--;
        memmove(vm->live+i,vm->live+i+1,(vm->count-i)*sizeof(nm_range));
        return NM_OK;
    }
    return NM_RANGE;
}

static unsigned attribute_size(nm_vertex_layout a) {
    switch (a.format) {
    case NM_FLOAT: return a.components*4;
    case NM_UNORM8: return a.components==4 ? 4 : 0;
    case NM_HALF: return a.components==2 || a.components==4 ? a.components*2 : 0;
    case NM_INT4: case NM_UINT4: return a.components==4 ? 16 : 0;
    default: return 0;
    }
}

static nm_status reflect(uint64_t base, nm_pipeline_reflection *r, nm_air_module_t *m,
                         const nm_vertex_layout *attrs) {
    nm_stage_layout *l = r->stages + m->stage;
    l->pointer_table = m->pointer_table = base + POINTERS + 256*m->stage;
    l->table_count = m->texture_base = r->compute ? 1 : r->colors;
    if (!m->types || !m->inst_count || !m->insts || (m->arg_count && !m->args)) return NM_INVALID;
    for (unsigned i=0;i<m->arg_count;i++) {
        const nm_air_arg_t *a = m->args+i;
        unsigned n=a->buffer_index;
        if (a->type_id>=m->type_count) return NM_INVALID;
        const nm_bc_type_t *t=m->types+a->type_id;
        if (a->array_ref || a->indirect_buffer || a->location_global) return NM_UNSUPPORTED;
        switch (a->kind) {
        case NM_ARG_BUFFER:
            if (n>=31 || l->buffers[n].access) return NM_SLOT;
            if (t->addr_space!=1 && t->addr_space!=2) return NM_UNSUPPORTED;
            l->buffers[n]=(nm_buffer_info){t->addr_space==2 ? NM_CONSTANT :
                a->writable ? NM_RW : NM_READ,a->buffer_size,a->buffer_align};
            break;
        case NM_ARG_TEXTURE:
            if (n>=16 || l->textures[n].access) return NM_SLOT;
            l->textures[n]=(nm_texture_info){a->write_only ? NM_WRITE : a->writable ? NM_RW : NM_READ,
                a->dimension,m->texture_base+n,a->sampled};
            if (l->table_count<=m->texture_base+n) l->table_count=m->texture_base+n+1;
            break;
        case NM_ARG_SAMPLER:
            if (n>=16 || (l->sampler_mask & (1u<<n))) return NM_SLOT;
            l->sampler_mask |= 1u<<n;
            if (l->sampler_count<=n) l->sampler_count=n+1;
            break;
        case NM_ARG_ATTRIBUTE:
            if (n>=16 || (r->attribute_mask & (1u<<n))) return NM_SLOT;
            if (!attrs) return NM_MISSING;
            if (attrs[n].buffer>=31) return NM_SLOT;
            if (!attrs[n].stride || attrs[n].stride>2048 || attrs[n].offset>2047 ||
                attrs[n].components<1 || attrs[n].components>4 ||
                !attribute_size(attrs[n]) || attrs[n].offset+attribute_size(attrs[n])>attrs[n].stride ||
                attrs[n].components!=(t->kind==NM_TY_VECTOR ? t->bits : 1)) return NM_LAYOUT;
            unsigned elem=t->kind==NM_TY_VECTOR ? t->elem_type : a->type_id;
            if (elem>=m->type_count) return NM_LAYOUT;
            const nm_bc_type_t *scalar=m->types+elem;
            if (attrs[n].format==NM_INT4 || attrs[n].format==NM_UINT4) {
                if (scalar->kind!=NM_TY_INT || scalar->bits!=32) return NM_LAYOUT;
            } else if (scalar->kind!=NM_TY_FLOAT && scalar->kind!=NM_TY_HALF) return NM_LAYOUT;
            r->attributes[n]=attrs[n];
            r->attribute_mask |= 1u<<n;
            break;
        case NM_ARG_VARYING:
            if (r->varying_count>=16) return NM_SLOT;
            if (a->flat) r->flat_mask |= 1u<<r->varying_count;
            if (a->linear) r->linear_mask |= 1u<<r->varying_count;
            r->varying_count++;
            break;
        case NM_ARG_IMAGEBLOCK:
        case NM_ARG_FUNCTION_TABLE: case NM_ARG_TARGET: return NM_UNSUPPORTED;
        default: break;
        }
    }
    return NM_OK;
}

void nm_pipeline_free(nm_pipeline *p) {
    if (!p) return;
    for (unsigned i=0;i<3;i++) free(p->table_relocs[i].entries);
    nm_intel_cs_binary_dispose(&p->cs);
    nm_render_dispose(&p->graphics);
    *p=(nm_pipeline){0};
}

nm_status nm_link(nm_pipeline *out, const nm_air_module_t *first, const nm_air_module_t *fs,
                  const nm_vertex_layout *attrs, bool depth, bool stencil, unsigned local_x) {
    return nm_link_at(out,first,fs,attrs,depth,stencil,local_x,NULL);
}

static nm_status link_pipeline(nm_pipeline *out, const nm_air_module_t *first, const nm_air_module_t *fs,
                     const nm_vertex_layout *attrs, bool depth, bool stencil, unsigned local_x,
                     const nm_va *vm, bool msaa4) {
    if ((vm && !vm->base) || !out || !first || first->stage!=(fs ? NM_AIR_STAGE_VERTEX : NM_AIR_STAGE_KERNEL) ||
        (fs && fs->stage!=NM_AIR_STAGE_FRAGMENT)) return NM_INVALID;
    *out=(nm_pipeline){0};
    out->base=vm ? vm->base : BASE;
    nm_pipeline_reflection *r=&out->reflection;
    r->compute=!fs;
    out->guard_grid=!fs && first->guard_grid;
    r->depth=depth;
    r->stencil=stencil;
    r->colors=fs ? fs->color_count : 0;
    if ((first->constant_count && !first->specialization) ||
        (fs && fs->constant_count && !fs->specialization)) return NM_MISSING;
    if (r->colors>4 || (!fs && (depth || stencil)) || first->varying_count>16) return NM_UNSUPPORTED;
    nm_air_module_t a=*first;
    nm_status status=reflect(out->base,r,&a,attrs);
    if (status) return status;
    if (!fs) {
        r->max_threads=a.max_work_group_size && a.max_work_group_size<1024 ? a.max_work_group_size : 1024;
        if (!local_x || local_x>r->max_threads) return NM_RANGE;
        char err[512]={0};
        if (!nm_compile_air_to_intel_cs(&a,local_x,&out->cs,err,sizeof(err))) {
            fprintf(stderr,"compute: %s\n",err);
            return NM_COMPILE;
        }
        r->simd=out->cs.simd_size;
        r->slm=out->cs.shared_bytes;
        memcpy(r->local,out->cs.local_size,sizeof(r->local));
    } else {
        nm_air_module_t b=*fs;
        status=reflect(out->base,r,&b,NULL);
        if (status) return status;
        nm_render_program *g=&out->graphics;
        if (!nm_compile_render_options(&a,&b,r->attribute_mask!=0,msaa4,false,g)) {
            fprintf(stderr,"graphics: %s\n",g->error);
            return NM_COMPILE;
        }
        r->uses_discard=g->fs.uses_kill;
        r->early_fragment_tests=g->fs.early_fragment_tests;
    }
    return NM_OK;
}

nm_status nm_link_at(nm_pipeline *out, const nm_air_module_t *first, const nm_air_module_t *fs,
                     const nm_vertex_layout *attrs, bool depth, bool stencil, unsigned local_x,
                     const nm_va *vm) {
    return link_pipeline(out,first,fs,attrs,depth,stencil,local_x,vm,false);
}

nm_status nm_link_relocatable(nm_pipeline *out, const nm_air_module_t *first, const nm_air_module_t *fs,
                              const nm_vertex_layout *attrs, bool depth, bool stencil, unsigned local_x) {
    if (!out || !first) return NM_INVALID;
    // Only the temporary AIR copies borrow the output. Concurrent compiles of
    // other widths and descriptors can safely share the original functions.
    nm_air_module_t a=*first,b;
    a.table_relocs=&out->table_relocs[fs ? NM_AIR_STAGE_VERTEX : NM_AIR_STAGE_KERNEL];
    if (fs) {
        b=*fs;
        b.table_relocs=&out->table_relocs[NM_AIR_STAGE_FRAGMENT];
    }
    nm_status err=nm_link(out,&a,fs ? &b : NULL,attrs,depth,stencil,local_x);
    if (!err) out->relocatable=true;
    return err;
}

nm_status nm_rebase_dispatch(nm_pipeline *dispatch, const nm_pipeline *owner, uint64_t base) {
    if (!owner || !owner->relocatable || !dispatch || dispatch==owner) return NM_INVALID;
    if (!base || (base&4095) || base>(1ull<<48)-FIRST_DATA) return NM_RANGE;
    *dispatch=*owner;
    dispatch->base=base;
    for (unsigned i=0;i<3;i++)
        if (dispatch->reflection.stages[i].pointer_table)
            dispatch->reflection.stages[i].pointer_table=base+POINTERS+256*i;
    return NM_OK;
}

static void relocate_table(const struct intel_device_info *info, const nm_pipeline *p,
                           unsigned stage, void *copy) {
    const struct nm_table_relocs *r=p->table_relocs+stage;
    if (!r->count) return;
    uint64_t table=p->reflection.stages[stage].pointer_table;
    struct intel_shader_reloc_value values[]={{NM_TABLE_LOW,(uint32_t)table},
                                              {NM_TABLE_HIGH,(uint32_t)(table>>32)}};
    const struct brw_stage_prog_data data={.num_relocs=r->count,.relocs=r->entries};
    const struct brw_isa_info isa={.devinfo=info};
    brw_write_shader_relocs(&isa,copy,&data,values,2);
}

nm_status nm_link_msaa4(nm_pipeline *out, const nm_air_module_t *vs, const nm_air_module_t *fs,
                        const nm_vertex_layout *attrs, const nm_va *vm) {
    if (!fs) return NM_INVALID;
    return link_pipeline(out,vs,fs,attrs,false,false,0,vm,true);
}

nm_status nm_link_library(nm_pipeline *out, const uint8_t *data, size_t length,
                          size_t first, size_t fragment, const nm_vertex_layout *attrs,
                          bool depth, bool stencil, unsigned local_x) {
    if (!out || !data || !length) return NM_INVALID;
    *out=(nm_pipeline){0};
    nm_metallib_t lib={0};
    nm_air_module_t m[2]={0};
    nm_status status=NM_INVALID;
    if (!direct(data,length,&lib)) goto done;
    for (unsigned i=0;i<1u+(fragment!=SIZE_MAX);i++) {
        size_t index=i ? fragment : first;
        if (index>=lib.function_count) { status=NM_SLOT; goto done; }
        const nm_metallib_fn_t *fn=lib.functions+index;
        char error[256];
        if (!nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,m+i,error,sizeof(error)) ||
            m[i].stage!=fn->stage) goto done;
    }
    status=nm_link(out,m,fragment==SIZE_MAX ? NULL : m+1,attrs,depth,stencil,local_x);
done:
    nm_air_module_dispose(m);
    nm_air_module_dispose(m+1);
    nm_metallib_dispose(&lib);
    return status;
}

static nm_status check(nm_range b, const nm_va *vm, uint64_t need, unsigned align) {
    if (!b.va) return NM_MISSING;
    if (!b.bytes || b.bytes<need || (align && b.va%align)) return NM_RANGE;
    for (size_t i=0;i<vm->count && vm->live[i].va<=b.va;i++) {
        nm_range a=vm->live[i];
        if (b.va-a.va<a.bytes && b.bytes<=a.bytes-(b.va-a.va)) return NM_OK;
    }
    return NM_RANGE;
}

static nm_status image_state(struct isl_device *dev, uint8_t *state, const nm_image *im,
                             unsigned slot, unsigned usage, const nm_va *vm,
                             unsigned dimension, bool cube_sample, bool vertex) {
    nm_status s=check(im->memory,vm,1,4);
    if (s) return s;
    const enum isl_format formats[]={ISL_FORMAT_B8G8R8A8_UNORM,ISL_FORMAT_R8G8B8A8_UNORM,
        ISL_FORMAT_R10G10B10A2_UNORM,ISL_FORMAT_B8G8R8A8_UNORM_SRGB,ISL_FORMAT_R11G11B10_FLOAT,
        ISL_FORMAT_R16G16B16A16_FLOAT,ISL_FORMAT_R32_FLOAT,ISL_FORMAT_R32G32_FLOAT,
        ISL_FORMAT_R8_UNORM,ISL_FORMAT_R8G8_UNORM,ISL_FORMAT_R16_UNORM,ISL_FORMAT_R16G16_UNORM};
    if (slot>=20 || !im->width || im->width>16384 || !im->height || im->height>16384 ||
        (unsigned)im->format>=sizeof(formats)/sizeof(*formats)) return NM_LAYOUT;
    unsigned bpp=isl_format_get_layout(formats[im->format])->bpb/8;
    if (im->pitch<bpp*im->width || im->pitch>131072 || im->pitch%bpp) return NM_LAYOUT;
    if (im->msaa4!=(dimension==NM_2D_MS)) return NM_LAYOUT;
    if (im->msaa4) {
        if (im->tile4 || usage==ISL_SURF_USAGE_STORAGE_BIT) return NM_LAYOUT;
        dimension=NM_2D;
    }
    if (usage==ISL_SURF_USAGE_STORAGE_BIT && im->format==NM_BGRA8_SRGB) return NM_UNSUPPORTED;
    if (dimension<NM_2D || dimension>NM_CUBE) return NM_UNSUPPORTED;
    unsigned layers=dimension==NM_2D ? 1 : im->layers;
    if (!layers || layers>2048 || (dimension==NM_2D && im->layers>1) ||
        (dimension==NM_CUBE && (layers!=6 || im->width!=im->height))) return NM_LAYOUT;
    if (cube_sample) usage |= ISL_SURF_USAGE_CUBE_BIT;
    struct isl_surf surf;
    struct isl_surf_init_info info={.dim=dimension==NM_3D ? ISL_SURF_DIM_3D : ISL_SURF_DIM_2D,.format=formats[im->format],
        .width=im->width,.height=im->height,.depth=dimension==NM_3D ? layers : 1,.levels=1,
        .array_len=dimension==NM_3D ? 1 : layers,.samples=im->msaa4 ? 4 : 1,
        .usage=im->msaa4 ? ISL_SURF_USAGE_RENDER_TARGET_BIT|ISL_SURF_USAGE_TEXTURE_BIT : usage,.row_pitch_B=im->pitch,
        .tiling_flags=im->msaa4 ? ISL_TILING_64_BIT : im->tile4 ? ISL_TILING_4_BIT : ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(dev,&surf,&info) || surf.row_pitch_B!=im->pitch ||
        (im->msaa4 && (surf.tiling!=ISL_TILING_64 || surf.msaa_layout!=ISL_MSAA_LAYOUT_ARRAY)) ||
        surf.size_B>im->memory.bytes || im->memory.va%surf.alignment_B) return NM_LAYOUT;
    struct isl_view view={.usage=usage,.format=surf.format,.levels=1,.array_len=layers,
                          .swizzle=ISL_SWIZZLE_IDENTITY};
    unsigned offset=(vertex ? VS_STATES : STATES)+64*slot;
    ((uint32_t *)(state+(vertex ? VS_TABLE : TABLE)))[slot]=offset;
    isl_surf_fill_state(dev,state+offset,.surf=&surf,.view=&view,.address=im->memory.va,.mocs=2);
    return NM_OK;
}

static nm_status bind_stage(struct isl_device *dev, uint8_t *mem, const nm_stage_layout *l,
                            const nm_resources *b, unsigned stage, const nm_va *vm) {
    uint8_t *state=mem+STATE;
    if (l->pointer_table!=vm->base+POINTERS+256*stage || l->table_count>20 || l->sampler_count>16)
        return NM_LAYOUT;
    for (unsigned i=0;i<31;i++) if (l->buffers[i].access) {
        nm_range buf=b->buffers[i];
        nm_status s=check(buf,vm,l->buffers[i].size,l->buffers[i].alignment);
        if (s) return s;
        memcpy(mem+POINTERS+256*stage+8*i,&b->buffers[i].va,8);
    }
    for (unsigned i=0;i<16;i++) {
        const nm_texture_info *t=l->textures+i;
        if (t->access) {
            if (t->access==NM_RW) return NM_UNSUPPORTED;
            nm_status s=image_state(dev,state,b->textures+i,t->bti,
                t->access==NM_READ ? ISL_SURF_USAGE_TEXTURE_BIT : ISL_SURF_USAGE_STORAGE_BIT,vm,
                t->dimension,t->dimension==NM_CUBE && t->sampled,stage==0);
            if (s) return s;
        }
        if (!(l->sampler_mask & (1u<<i))) continue;
        if (!b->samplers[i]) return NM_MISSING;
        if ((unsigned)b->samplers[i]>NM_LINEAR) return NM_UNSUPPORTED;
        bool linear=b->samplers[i]==NM_LINEAR;
        const nm_sampler *s=b->sampler_state+i;
        static const unsigned address[]={TCM_CLAMP,TCM_WRAP,TCM_MIRROR,TCM_CLAMP_BORDER};
        // Intel prefilter encodes the reject condition with operands reversed.
        static const unsigned shadow[]={PREFILTEROP_ALWAYS,PREFILTEROP_LEQUAL,PREFILTEROP_NOTEQUAL,
            PREFILTEROP_LESS,PREFILTEROP_GEQUAL,PREFILTEROP_EQUAL,PREFILTEROP_GREATER,PREFILTEROP_NEVER};
        if ((unsigned)s->x>NM_BORDER || (unsigned)s->y>NM_BORDER ||
            (unsigned)s->z>NM_BORDER || (unsigned)s->compare>NM_ALWAYS) return NM_INVALID;
        unsigned border=0;
        if (s->x==NM_BORDER || s->y==NM_BORDER || s->z==NM_BORDER) {
            // Two banks after the pointer tables. Compute and fragment are exclusive.
            border=0x5400-STATE+64*(i+16*!!stage);
            memcpy(state+border,s->border,sizeof(s->border));
        }
        GFX125_SAMPLER_STATE_pack(NULL,state+(stage ? SAMPLER : VS_SAMPLERS)+16*i,&(struct GFX125_SAMPLER_STATE){
            .MinModeFilter=linear ? MAPFILTER_LINEAR : MAPFILTER_NEAREST,
            .MagModeFilter=linear ? MAPFILTER_LINEAR : MAPFILTER_NEAREST,
            .UAddressMinFilterRoundingEnable=linear,.UAddressMagFilterRoundingEnable=linear,
            .VAddressMinFilterRoundingEnable=linear,.VAddressMagFilterRoundingEnable=linear,
            .ShadowFunction=shadow[s->compare],.BorderColorPointer=border,
            .TCXAddressControlMode=address[s->x],.TCYAddressControlMode=address[s->y],
            .TCZAddressControlMode=address[s->z]});
    }
    return NM_OK;
}

static bool rect_ok(nm_rect v, unsigned w, unsigned h) {
    return v.width && v.height && v.x<w && v.y<h && v.width<=w-v.x && v.height<=h-v.y;
}

static bool overlap(nm_range a,nm_range b) {
    return a.va>=b.va ? a.va-b.va<b.bytes : b.va-a.va<a.bytes;
}

static nm_status render(uint8_t *mem, const nm_pipeline *pipeline, const nm_bindings *b,
                        struct isl_device *device, size_t *bytes) {
    const nm_render_program *p=&pipeline->graphics;
    const nm_pipeline_reflection *r=&pipeline->reflection;
    const nm_stage_layout *fs=&r->stages[1];
    const unsigned mocs=2;
    uint8_t *state=mem+STATE;
    unsigned w=b->color_attachments[0].width,h=b->color_attachments[0].height;
    if (!p->validated || !p->vs_code || !p->fs_code || !(p->fs.dispatch_8 || p->fs.dispatch_16 || p->fs.dispatch_32) ||
        p->vs.base.base.total_scratch || p->fs.base.total_scratch ||
        p->vs.base.base.program_size>4096 || p->fs.base.program_size>4096 ||
        p->fs.num_varying_inputs>16 || r->varying_count>16 ||
        ((p->vs.uses_vertexid || p->vs.uses_instanceid) && r->attribute_mask) || !r->colors || r->colors>4)
        return NM_UNSUPPORTED;
    for (unsigned i=0;i<p->fs.num_varying_inputs;i++)
        if (p->vs.base.vue_map.varying_to_slot[VARYING_SLOT_VAR0+i]!=(int)i+2 ||
            p->fs.urb_setup[VARYING_SLOT_VAR0+i]!=(int)i) return NM_LAYOUT;
    static const unsigned factors[]={BLENDFACTOR_ZERO,BLENDFACTOR_ONE,BLENDFACTOR_SRC_ALPHA,
        BLENDFACTOR_INV_SRC_ALPHA,BLENDFACTOR_DST_ALPHA,BLENDFACTOR_INV_DST_ALPHA,
        BLENDFACTOR_SRC_COLOR,BLENDFACTOR_INV_SRC_COLOR,BLENDFACTOR_DST_COLOR,BLENDFACTOR_INV_DST_COLOR};
    nm_blend primary={b->blend,NM_SRC_ALPHA,NM_INV_SRC_ALPHA,NM_ADD};
    for (unsigned i=0;i<r->colors;i++) {
        nm_blend blend=b->independent_blend ? b->targets[i] : primary;
        if ((unsigned)blend.src>NM_INV_DST_COLOR || (unsigned)blend.dst>NM_INV_DST_COLOR ||
            (unsigned)blend.op>NM_MAX) return NM_INVALID;
        if (!i) primary=blend;
        const nm_image *im=b->color_attachments+i;
        if (!im->memory.va) return NM_MISSING;
        for (unsigned j=0;j<i;j++)
            if (overlap(im->memory,b->color_attachments[j].memory)) return NM_LAYOUT;
        if ((r->depth && overlap(im->memory,b->depth)) ||
            (r->stencil && overlap(im->memory,b->stencil))) return NM_LAYOUT;
        nm_status s=image_state(device,state,im,i,ISL_SURF_USAGE_RENDER_TARGET_BIT,
                                b->vm,p->multisample ? NM_2D_MS : NM_2D,false,false);
        if (s) return s;
        if (im->width!=w || im->height!=h) return NM_LAYOUT;
        GFX125_BLEND_STATE_ENTRY_pack(NULL,state+BLEND+4+8*i,&(struct GFX125_BLEND_STATE_ENTRY){
            .ColorBufferBlendEnable=blend.enable,.ColorBlendFunction=blend.op,.AlphaBlendFunction=blend.op,.ColorClampRange=COLORCLAMP_RTFORMAT,
            .PreBlendColorClampEnable=true,.PostBlendColorClampEnable=true,
            .SourceBlendFactor=factors[blend.src],.DestinationBlendFactor=factors[blend.dst],
            .SourceAlphaBlendFactor=factors[blend.src],.DestinationAlphaBlendFactor=factors[blend.dst]});
    }
    nm_rect v=b->viewport,c=b->scissor;
    if (!rect_ok(v,w,h) || !rect_ok(c,w,h) || (unsigned)b->cull>NM_BACK ||
        b->vertices<3 || b->vertices>65536 || b->first_vertex>UINT32_MAX-(b->vertices-1)) return NM_RANGE;
    if (b->first_vertex && (b->index_type!=NM_DIRECT || b->indirect.va)) return NM_INVALID;
    GFX125_SF_CLIP_VIEWPORT_pack(NULL,state+VIEW,&(struct GFX125_SF_CLIP_VIEWPORT){
        .ViewportMatrixElementm00=v.width*.5f,.ViewportMatrixElementm11=v.height*-.5f,
        .ViewportMatrixElementm22=1,.ViewportMatrixElementm30=v.x+v.width*.5f,
        .ViewportMatrixElementm31=v.y+v.height*.5f,.XMinViewPort=v.x,.YMinViewPort=v.y,
        .XMaxViewPort=v.x+v.width-1,.YMaxViewPort=v.y+v.height-1,
        .XMinClipGuardband=-1,.YMinClipGuardband=-1,.XMaxClipGuardband=1,.YMaxClipGuardband=1});
    GFX125_CC_VIEWPORT_pack(NULL,state+CC,&(struct GFX125_CC_VIEWPORT){.MaximumDepth=1});
    GFX125_SCISSOR_RECT_pack(NULL,state+CLIP_RECT,&(struct GFX125_SCISSOR_RECT){
        .ScissorRectangleXMin=c.x,.ScissorRectangleYMin=c.y,
        .ScissorRectangleXMax=c.x+c.width-1,.ScissorRectangleYMax=c.y+c.height-1});
    memcpy(mem+VS_OFFSET,p->vs_code,p->vs.base.base.program_size);
    memcpy(mem+FS_OFFSET,p->fs_code,p->fs.base.program_size);
    relocate_table(p->dev,pipeline,NM_AIR_STAGE_VERTEX,mem+VS_OFFSET);
    relocate_table(p->dev,pipeline,NM_AIR_STAGE_FRAGMENT,mem+FS_OFFSET);
    unsigned pages=1;
    for (unsigned stage=0;stage<2;stage++) {
        for (unsigned i=0;i<r->stages[stage].sampler_count;i++) {
            const nm_sampler *s=b->stages[stage].sampler_state+i;
            if (s->x==NM_BORDER || s->y==NM_BORDER || s->z==NM_BORDER) pages=3;
        }
    }
    uint32_t *dw=render_setup_at((uint32_t *)mem,p,false,pipeline->base,pages);
    const nm_stage_layout *vs=r->stages;
    if (vs->table_count>r->colors) EMIT(3DSTATE_BINDING_TABLE_POINTERS_VS,.PointertoVSBindingTable=VS_TABLE);
    if (vs->sampler_count) EMIT(3DSTATE_SAMPLER_STATE_POINTERS_VS,.PointertoVSSamplerState=VS_SAMPLERS);
    if (fs->sampler_count) EMIT(3DSTATE_SAMPLER_STATE_POINTERS_PS,.PointertoPSSamplerState=SAMPLER);
    EMIT(3DSTATE_SCISSOR_STATE_POINTERS,.ScissorRectPointer=CLIP_RECT);
    EMIT(3DSTATE_DRAWING_RECTANGLE,.ClippedDrawingRectangleXMax=w-1,.ClippedDrawingRectangleYMax=h-1);
    if (p->multisample) {
        EMIT(3DSTATE_SAMPLE_PATTERN,._1xSample0XOffset=.5f,._1xSample0YOffset=.5f,
             ._4xSample0XOffset=3/8.f,._4xSample0YOffset=1/8.f,
             ._4xSample1XOffset=7/8.f,._4xSample1YOffset=3/8.f,
             ._4xSample2XOffset=1/8.f,._4xSample2YOffset=5/8.f,
             ._4xSample3XOffset=5/8.f,._4xSample3YOffset=7/8.f);
    } else {
        EMIT(3DSTATE_SAMPLE_PATTERN,._1xSample0XOffset=.5f,._1xSample0YOffset=.5f);
    }
    EMIT(3DSTATE_MULTISAMPLE,.NumberofMultisamples=p->multisample ? 2 : 0);
    EMIT(3DSTATE_SAMPLE_MASK,.SampleMask=p->multisample ? 15 : 1);
    if ((b->depth_test && (!r->depth || (unsigned)b->depth_compare>NM_ALWAYS)) ||
        (b->depth_write && !b->depth_test)) return NM_INVALID;
    if (r->depth || r->stencil) {
        if (r->depth && r->stencil && overlap(b->depth,b->stencil)) return NM_LAYOUT;
        struct isl_surf planes[2];
        const nm_range ranges[]={b->depth,b->stencil};
        const unsigned usage[]={ISL_SURF_USAGE_DEPTH_BIT,ISL_SURF_USAGE_STENCIL_BIT};
        for (unsigned i=0;i<2;i++) {
            if (!(i ? r->stencil : r->depth)) continue;
            struct isl_surf *s=planes+i;
            if (!isl_surf_init_s(device,s,&(struct isl_surf_init_info){
                .dim=ISL_SURF_DIM_2D,.format=i ? ISL_FORMAT_R8_UINT : ISL_FORMAT_R32_FLOAT,
                .width=w,.height=h,.depth=1,.levels=1,.array_len=1,.samples=1,
                .usage=usage[i],.tiling_flags=ISL_TILING_4_BIT})) return NM_LAYOUT;
            nm_status err=check(ranges[i],b->vm,s->size_B,s->alignment_B);
            if (err) return err;
        }
        unsigned first=r->depth ? 0 : 1;
        struct isl_view view={.format=planes[first].format,.usage=usage[first],.levels=1,.array_len=1};
        isl_emit_depth_stencil_hiz(device,dw,.depth_surf=r->depth ? planes : NULL,
            .stencil_surf=r->stencil ? planes+1 : NULL,.view=&view,
            .depth_address=b->depth.va,.stencil_address=b->stencil.va,.mocs=mocs,.depth_clear_value=1);
        dw+=device->ds.size/4;
        // ISL enables the bound surface. WM controls compare and writes independently.
        static const unsigned compare[]={COMPAREFUNCTION_NEVER,COMPAREFUNCTION_LESS,
            COMPAREFUNCTION_EQUAL,COMPAREFUNCTION_LEQUAL,COMPAREFUNCTION_GREATER,
            COMPAREFUNCTION_NOTEQUAL,COMPAREFUNCTION_GEQUAL,COMPAREFUNCTION_ALWAYS};
        EMIT(3DSTATE_WM_DEPTH_STENCIL,.DepthTestEnable=b->depth_test,.DepthBufferWriteEnable=b->depth_write,
             .DepthTestFunction=b->depth_test ? compare[b->depth_compare] : COMPAREFUNCTION_ALWAYS,
             .StencilTestEnable=r->stencil,
             .StencilTestFunction=COMPAREFUNCTION_EQUAL,.StencilReferenceValue=b->stencil_reference,
             .StencilTestMask=255);
    } else {
        EMIT(3DSTATE_DEPTH_BUFFER, .SurfaceType = SURFTYPE_NULL, .SurfaceFormat = D32_FLOAT,
             .TiledMode = TILE4, .MOCS = mocs);
        EMIT(3DSTATE_STENCIL_BUFFER, .MOCS = mocs);
        EMIT(3DSTATE_HIER_DEPTH_BUFFER, .MOCS = mocs);
        EMIT(3DSTATE_WM_DEPTH_STENCIL);
    }
    EMIT(3DSTATE_WM_HZ_OP);
    EMIT(3DSTATE_VF);
    EMIT(3DSTATE_VF_TOPOLOGY, .PrimitiveTopologyType = b->strip ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST);
    unsigned count=__builtin_popcount(r->attribute_mask);
    if (count) {
        if (r->attribute_mask>65535 || p->vs.inputs_read!=((uint64_t)r->attribute_mask<<VERT_ATTRIB_GENERIC0))
            return NM_LAYOUT;
        struct GFX125_3DSTATE_VERTEX_BUFFERS vb={GFX125_3DSTATE_VERTEX_BUFFERS_header};
        vb.DWordLength=1+count*GFX125_VERTEX_BUFFER_STATE_length-GFX125_3DSTATE_VERTEX_BUFFERS_length_bias;
        GFX125_3DSTATE_VERTEX_BUFFERS_pack(NULL,dw++,&vb);
        unsigned index=0;
        for (unsigned i=0;i<16;i++) if (r->attribute_mask&(1u<<i)) {
            nm_vertex_layout a=r->attributes[i];
            if (a.buffer>=31 || a.components<1 || a.components>4) return NM_SLOT;
            nm_range buf=b->stages[0].buffers[a.buffer];
            nm_status s=check(buf,b->vm,((uint64_t)b->first_vertex+b->vertices-1)*a.stride+a.offset+attribute_size(a),a.format==NM_HALF ? 2 : a.format==NM_UNORM8 ? 1 : 4);
            if (s) return s;
            if (buf.bytes>UINT32_MAX) return NM_RANGE;
            GFX125_VERTEX_BUFFER_STATE_pack(NULL,dw,&(struct GFX125_VERTEX_BUFFER_STATE){
                .VertexBufferIndex=index++,.BufferPitch=a.stride,.AddressModifyEnable=true,
                .MOCS=mocs,.BufferStartingAddress=buf.va,.BufferSize=buf.bytes});
            dw+=GFX125_VERTEX_BUFFER_STATE_length;
        }
        struct GFX125_3DSTATE_VERTEX_ELEMENTS ve={GFX125_3DSTATE_VERTEX_ELEMENTS_header};
        ve.DWordLength=1+count*GFX125_VERTEX_ELEMENT_STATE_length-GFX125_3DSTATE_VERTEX_ELEMENTS_length_bias;
        GFX125_3DSTATE_VERTEX_ELEMENTS_pack(NULL,dw++,&ve);
        index=0;
        const unsigned formats[]={ISL_FORMAT_R32_FLOAT,ISL_FORMAT_R32G32_FLOAT,
            ISL_FORMAT_R32G32B32_FLOAT,ISL_FORMAT_R32G32B32A32_FLOAT};
        for (unsigned i=0;i<16;i++) if (r->attribute_mask&(1u<<i)) {
            nm_vertex_layout a=r->attributes[i];
            GFX125_VERTEX_ELEMENT_STATE_pack(NULL,dw,&(struct GFX125_VERTEX_ELEMENT_STATE){
                .Valid=true,.VertexBufferIndex=index++,.SourceElementOffset=a.offset,
                .SourceElementFormat=a.format==NM_UNORM8 ? ISL_FORMAT_R8G8B8A8_UNORM :
                    a.format==NM_INT4 ? ISL_FORMAT_R32G32B32A32_SINT :
                    a.format==NM_UINT4 ? ISL_FORMAT_R32G32B32A32_UINT :
                    a.format==NM_HALF ? (a.components==2 ? ISL_FORMAT_R16G16_FLOAT : ISL_FORMAT_R16G16B16A16_FLOAT) :
                    formats[a.components-1],.Component0Control=VFCOMP_STORE_SRC,
                .Component1Control=a.components>=2 ? VFCOMP_STORE_SRC : VFCOMP_STORE_0,
                .Component2Control=a.components>=3 ? VFCOMP_STORE_SRC : VFCOMP_STORE_0,
                .Component3Control=a.components>=4 ? VFCOMP_STORE_SRC : VFCOMP_STORE_1_FP});
            dw+=GFX125_VERTEX_ELEMENT_STATE_length;
        }
        for (unsigned i=0;i<count;i++) EMIT(3DSTATE_VF_INSTANCING,.VertexElementIndex=i);
        EMIT(3DSTATE_VF_SGVS);
    } else {
        GFX125_3DSTATE_VERTEX_ELEMENTS_pack(NULL, dw++, &(struct GFX125_3DSTATE_VERTEX_ELEMENTS){
            GFX125_3DSTATE_VERTEX_ELEMENTS_header });
        GFX125_VERTEX_ELEMENT_STATE_pack(NULL, dw, &(struct GFX125_VERTEX_ELEMENT_STATE){
            .Valid = true, .SourceElementFormat = ISL_FORMAT_R32G32_UINT,
            .Component0Control = VFCOMP_STORE_0, .Component1Control = VFCOMP_STORE_0,
            .Component2Control = VFCOMP_STORE_0, .Component3Control = VFCOMP_STORE_0,
        });
        dw += GFX125_VERTEX_ELEMENT_STATE_length;
        EMIT(3DSTATE_VF_INSTANCING);
        EMIT(3DSTATE_VF_SGVS, .VertexIDEnable = true, .VertexIDComponentNumber = COMP_2,
             .InstanceIDEnable = p->vs.uses_instanceid, .InstanceIDComponentNumber = COMP_3);
    }
    EMIT(3DSTATE_VF_SGVS_2);
    const unsigned culls[]={CULLMODE_NONE,CULLMODE_FRONT,CULLMODE_BACK};
    EMIT(3DSTATE_VS, .BindingTableEntryCount=vs->table_count>r->colors ? vs->table_count : 0,
         .SamplerCount=(vs->sampler_count+3)/4, .KernelStartPointer = 0, .Enable = true, .SIMD8DispatchEnable = true,
         .MaximumNumberofThreads = p->vs_threads - 1,
         .VertexURBEntryReadLength = p->vs.base.urb_read_length,
         .DispatchGRFStartRegisterForURBData = p->vs.base.base.dispatch_grf_start_reg);
    EMIT(3DSTATE_HS);
    EMIT(3DSTATE_TE);
    EMIT(3DSTATE_DS);
    EMIT(3DSTATE_GS);
    EMIT(3DSTATE_STREAMOUT);
    EMIT(3DSTATE_CLIP, .ClipEnable = true, .ViewportXYClipTestEnable = true,
         .APIMode = APIMODE_D3D, .MinimumPointWidth = 1, .MaximumPointWidth = 1);
    EMIT(3DSTATE_SF, .ViewportTransformEnable = true, .DerefBlockSize = p->urb.deref_block_size,
         .LineWidth = 1, .PointWidth = 1);
    bool has_bias = b->depth_bias != 0.0f || b->depth_slope != 0.0f || b->depth_bias_clamp != 0.0f;
    unsigned fill = b->wireframe ? FILL_MODE_WIREFRAME : FILL_MODE_SOLID;
    // Enabling ForceMultisampling here loses partial coverage on 7D55.
    EMIT(3DSTATE_RASTER, .CullMode = culls[b->cull], .FrontWinding = b->ccw_front ? CounterClockwise : Clockwise,
         .FrontFaceFillMode = fill, .BackFaceFillMode = fill,
         .GlobalDepthOffsetEnableSolid = has_bias && !b->wireframe,
         .GlobalDepthOffsetEnableWireframe = has_bias && b->wireframe,
         .GlobalDepthOffsetConstant = b->depth_bias,
         .GlobalDepthOffsetScale = b->depth_slope,
         .GlobalDepthOffsetClamp = b->depth_bias_clamp,
         .APIMode = DX101, .DXMultisampleRasterizationEnable = p->multisample,
         .ForceMultisampling = false, .ScissorRectangleEnable = true,
         .ViewportZNearClipTestEnable = !b->depth_clamp, .ViewportZFarClipTestEnable = !b->depth_clamp);
    unsigned n=p->fs.num_varying_inputs;
    struct GFX125_3DSTATE_SBE sbe={GFX125_3DSTATE_SBE_header,
        .NumberofSFOutputAttributes=n,.ForceVertexURBEntryReadLength=true,
        .VertexURBEntryReadLength=n ? (n+1)/2 : 1,.ForceVertexURBEntryReadOffset=true,
        .VertexURBEntryReadOffset=1,.ConstantInterpolationEnable=p->fs.flat_inputs};
    for (unsigned i=0;i<n;i++) sbe.AttributeActiveComponentFormat[i]=ACTIVE_COMPONENT_XYZW;
    GFX125_3DSTATE_SBE_pack(NULL,dw,&sbe);
    dw+=GFX125_3DSTATE_SBE_length;
    EMIT(3DSTATE_WM, .EarlyDepthStencilControl=r->early_fragment_tests ? EDSC_PREPS : EDSC_NORMAL,
         .BarycentricInterpolationMode = p->fs.barycentric_interp_modes,
         .ForceThreadDispatchEnable = ForceON);
    struct GFX125_3DSTATE_PS ps={GFX125_3DSTATE_PS_header,
        ._8PixelDispatchEnable=p->fs.dispatch_8,._16PixelDispatchEnable=p->fs.dispatch_16,
        ._32PixelDispatchEnable=p->fs.dispatch_32,.BindingTableEntryCount=fs->table_count,
        .SamplerCount=(fs->sampler_count+3)/4,.VectorMaskEnable=p->fs.uses_vmask,
        .MaximumNumberofThreadsPerPSD=p->ps_threads-1};
    unsigned ksp[3]={0},grf[3]={0};
    for (unsigned i=0;i<3;i++) if (brw_wm_state_has_ksp(ps,i)) {
        unsigned off=brw_fs_prog_data_prog_offset(&p->fs,ps,i);
        if (off>=p->fs.base.program_size || off%64) return NM_LAYOUT;
        ksp[i]=FS_OFFSET-VS_OFFSET+off;
        grf[i]=brw_fs_prog_data_dispatch_grf_start_reg(&p->fs,ps,i);
    }
    ps.KernelStartPointer0=ksp[0];
    ps.KernelStartPointer1=ksp[1];
    ps.KernelStartPointer2=ksp[2];
    ps.DispatchGRFStartRegisterForConstantSetupData0=grf[0];
    ps.DispatchGRFStartRegisterForConstantSetupData1=grf[1];
    ps.DispatchGRFStartRegisterForConstantSetupData2=grf[2];
    GFX125_3DSTATE_PS_pack(NULL,dw,&ps);
    dw+=GFX125_3DSTATE_PS_length;
    EMIT(3DSTATE_PS_EXTRA, .PixelShaderValid = true, .AttributeEnable = p->fs.num_varying_inputs != 0,
         .PixelShaderUsesSourceDepth = p->fs.uses_src_depth,
         .PixelShaderUsesSourceW = p->fs.uses_src_w,
         .PixelShaderRequiresSourceDepthandorWPlaneCoefficients = p->fs.uses_depth_w_coefficients,
         .PixelShaderKillsPixel = p->fs.uses_kill);
    EMIT(3DSTATE_PS_BLEND, .HasWriteableRT = true, .ColorBufferBlendEnable = primary.enable,
         .SourceBlendFactor = factors[primary.src],
         .DestinationBlendFactor = factors[primary.dst],
         .SourceAlphaBlendFactor = factors[primary.src],
         .DestinationAlphaBlendFactor = factors[primary.dst]);
    if ((unsigned)b->index_type>NM_U32) return NM_INVALID;
    bool indexed=b->index_type!=NM_DIRECT;
    if (indexed) {
        unsigned width=b->index_type==NM_U16 ? 2 : 4;
        nm_status err=check(b->indices,b->vm,(uint64_t)b->vertices*width,width);
        if (err) return err;
        if (b->indices.bytes>UINT32_MAX || b->indices.bytes%width) return NM_RANGE;
        EMIT(3DSTATE_INDEX_BUFFER,.MOCS=mocs,.IndexFormat=width==2 ? INDEX_WORD : INDEX_DWORD,
             .BufferStartingAddress=b->indices.va,.BufferSize=b->indirect.va ? b->indices.bytes : b->vertices*width);
    }
    if (b->indirect.va) {
        nm_status err=check(b->indirect,b->vm,indexed ? 20 : 16,4);
        if (err) return err;
        // Indexed draws use VF attributes only. SGVS base-vertex semantics
        // still need separate validation for vertex_id / instance_id shaders.
        if (indexed && !r->attribute_mask) return NM_UNSUPPORTED;
        const unsigned regs[]={0x2434,0x2438,0x2430,0x243c};
        for (unsigned i=0;i<4;i++) {
            unsigned field=indexed && i==3 ? 4 : i;
            load_cs_register(&dw,regs[i],b->indirect.va+4*field);
        }
        load_cs_register(&dw,0x2440,indexed ? b->indirect.va+12 : pipeline->base+SYNC+64);
        EMIT(3DPRIMITIVE,.PrimitiveTopologyType=b->strip ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST,
             .VertexAccessType=indexed ? RANDOM : SEQUENTIAL,.IndirectParameterEnable=true);
    } else {
        GFX125_3DPRIMITIVE_pack(NULL,dw,&(struct GFX125_3DPRIMITIVE){GFX125_3DPRIMITIVE_header,
            .PrimitiveTopologyType=b->strip ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST,
            .VertexAccessType=indexed ? RANDOM : SEQUENTIAL,.StartVertexLocation=b->first_vertex,
            .VertexCountPerInstance=b->vertices,.InstanceCount=b->instances ? b->instances : 1});
        dw+=GFX125_3DPRIMITIVE_length;
    }
    EMIT(PIPE_CONTROL,.CommandStreamerStallEnable=true,.RenderTargetCacheFlushEnable=true,
         .DepthCacheFlushEnable=r->depth || r->stencil,.TileCacheFlushEnable=true,.DCFlushEnable=true,
         .PostSyncOperation=WriteImmediateData,.Address=pipeline->base+SYNC+8,.ImmediateData=POST);
#ifdef NM_OLED
    EMIT(PIPE_CONTROL,.CommandStreamerStallEnable=true,.PostSyncOperation=WriteTimestamp,
         .Address=pipeline->base+SYNC+24);
#endif
    EMIT(MI_BATCH_BUFFER_END);
    *bytes=(uint8_t *)dw-mem;
    return NM_OK;
}

nm_status nm_encode(const nm_pipeline *p, const nm_bindings *b, void *arena, size_t capacity,
                    size_t *bytes) {
    if (!bytes) return NM_INVALID;
    *bytes=0;
    if (!p || !b || !arena || (uintptr_t)arena%8 || capacity<FIRST_DATA ||
        !b->vm || !b->vm->base || p->base!=b->vm->base) return NM_INVALID;
    uint8_t *mem=arena;
    memset(mem,0,FIRST_DATA);
    const nm_pipeline_reflection *r=&p->reflection;
    struct intel_device_info info={0};
    if (!intel_get_device_info_for_build(0x7d55,&info)) return NM_UNSUPPORTED;
    info.mem_alignment=4096;
    struct isl_device dev={0};
    isl_device_init(&dev,&info);
    for (unsigned i=r->compute ? 2 : 0;i<(r->compute ? 3u : 2u);i++) {
        nm_status s=bind_stage(&dev,mem,r->stages+i,b->stages+i,i,b->vm);
        if (s) return s;
    }
    if (!r->compute) {
        nm_status status=render(mem,p,b,&dev,bytes);
        if (status) memset(mem,0,VS_OFFSET);
        return status;
    }
    const nm_intel_cs_binary_t *cs=&p->cs;
    if (!cs->validated || !cs->binary || cs->scratch_bytes || cs->push_size ||
        cs->binary_size>STATE-VS_OFFSET || cs->prog_offset>=cs->binary_size ||
        cs->prog_offset%64 || cs->shared_bytes>32768) return NM_UNSUPPORTED;
    if (b->indirect.va) {
        nm_status err=check(b->indirect,b->vm,12,4);
        if (err) return err;
    }
    uint64_t invocations=1;
    for (unsigned i=0;i<3;i++) {
        if (!b->groups[i] || b->groups[i]>65535 || !cs->local_size[i] || cs->local_size[i]>1024) return NM_RANGE;
        invocations*=b->groups[i]*cs->local_size[i];
        if (invocations>UINT32_MAX) return NM_RANGE;
    }
    uint32_t *grid=(uint32_t *)(mem+POINTERS+3*256);
    for (unsigned i=0;i<3;i++) {
        grid[i]=b->groups[i];
        uint32_t extent=b->groups[i]*cs->local_size[i];
        if (p->guard_grid) {
            if (b->indirect.va || cs->uses_barrier || cs->shared_bytes) return NM_UNSUPPORTED;
            if (b->grid_threads[i]>extent || b->grid_threads[i]<=extent-cs->local_size[i]) return NM_RANGE;
            extent=b->grid_threads[i];
        } else if (b->grid_threads[i]) return NM_INVALID;
        grid[4+i]=extent;
    }
    memcpy(mem+VS_OFFSET,cs->binary,cs->binary_size);
    relocate_table(&info,p,NM_AIR_STAGE_KERNEL,mem+VS_OFFSET);
    const nm_stage_layout *l=r->stages+2;
    *bytes=emit_compute_layout(arena,cs,p->base+VS_OFFSET,0,0,0,p->base+SYNC+8,
        b->groups[0],b->groups[1],p->base+STATE,b->groups[2],b->indirect.va,l->table_count,l->sampler_count);
    return *bytes ? NM_OK : NM_LAYOUT;
}
