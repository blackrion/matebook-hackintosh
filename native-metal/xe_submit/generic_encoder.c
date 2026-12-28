// SPDX-License-Identifier: MIT
#define NM_GENERIC
#include "generic_encoder.h"
#include "compute_batch.h"
#include "render_setup.h"
#include "../air/direct.h"

enum { POINTERS = 0x5000, FIRST_DATA = 0x6000, STATES = 1024, CLIP_RECT = 768,
       VS_STATES = 2304, VS_SAMPLERS = 3584, VS_TABLE = 3840 };

static nm_status reflect(nm_pipeline_reflection *r, nm_air_module_t *m,
                         const nm_vertex_layout *attrs) {
    nm_stage_layout *l = r->stages + m->stage;
    l->pointer_table = m->pointer_table = BASE + POINTERS + 256*m->stage;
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
                attrs[n].offset+4*attrs[n].components>attrs[n].stride ||
                attrs[n].components!=(t->kind==NM_TY_VECTOR ? t->bits : 1)) return NM_LAYOUT;
            r->attributes[n]=attrs[n];
            r->attribute_mask |= 1u<<n;
            break;
        case NM_ARG_VARYING:
            if (r->varying_count>=16) return NM_SLOT;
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
    nm_intel_cs_binary_dispose(&p->cs);
    nm_render_dispose(&p->graphics);
    *p=(nm_pipeline){0};
}

nm_status nm_link(nm_pipeline *out, const nm_air_module_t *first, const nm_air_module_t *fs,
                  const nm_vertex_layout *attrs, bool depth, bool stencil, unsigned local_x) {
    if (!out || !first || first->stage!=(fs ? NM_AIR_STAGE_VERTEX : NM_AIR_STAGE_KERNEL) ||
        (fs && fs->stage!=NM_AIR_STAGE_FRAGMENT)) return NM_INVALID;
    *out=(nm_pipeline){0};
    nm_pipeline_reflection *r=&out->reflection;
    r->compute=!fs;
    r->depth=depth;
    r->stencil=stencil;
    r->colors=fs ? fs->color_count : 0;
    if (r->colors>4 || (!fs && (depth || stencil)) || (depth && stencil)) return NM_UNSUPPORTED;
    nm_air_module_t a=*first;
    nm_status status=reflect(r,&a,attrs);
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
        status=reflect(r,&b,NULL);
        if (status) return status;
        nm_render_program *g=&out->graphics;
        if (!nm_compile_render_options(&a,&b,r->attribute_mask!=0,false,false,g)) return NM_COMPILE;
        r->uses_discard=g->fs.uses_kill;
        r->early_fragment_tests=g->fs.early_fragment_tests;
    }
    return NM_OK;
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

// This backend owns one contiguous private VM arena plus the bound RT pages.
static nm_status check(nm_range b, uint64_t end, uint64_t need, unsigned align) {
    if (!b.va) return NM_MISSING;
    if (b.va<BASE+FIRST_DATA || b.va>=end || !b.bytes || b.bytes>end-b.va ||
        b.bytes<need || (align && b.va%align)) return NM_RANGE;
    return NM_OK;
}

static nm_status image_state(struct isl_device *dev, uint8_t *state, const nm_image *im,
                             unsigned slot, unsigned usage, uint64_t end,
                             unsigned dimension, bool cube_sample, bool vertex) {
    nm_status s=check(im->memory,end,1,4);
    if (s) return s;
    if (im->memory.va<BASE+RT && im->memory.bytes>BASE+RT-im->memory.va) return NM_RANGE;
    if (slot>=20 || im->width<1 || im->width>16384 || im->height<1 || im->height>16384 ||
        im->pitch<4*im->width || im->pitch>131072 || im->pitch%4 ||
        (unsigned)im->format>NM_RGB10A2) return NM_LAYOUT;
    const enum isl_format formats[]={ISL_FORMAT_B8G8R8A8_UNORM,ISL_FORMAT_R8G8B8A8_UNORM,
                                     ISL_FORMAT_R10G10B10A2_UNORM};
    if (dimension<NM_2D || dimension>NM_CUBE) return NM_UNSUPPORTED;
    unsigned layers=dimension==NM_2D ? 1 : im->layers;
    if (!layers || layers>2048 || (dimension==NM_2D && im->layers>1) ||
        (dimension==NM_CUBE && (layers!=6 || im->width!=im->height))) return NM_LAYOUT;
    if (cube_sample) usage |= ISL_SURF_USAGE_CUBE_BIT;
    struct isl_surf surf;
    struct isl_surf_init_info info={.dim=dimension==NM_3D ? ISL_SURF_DIM_3D : ISL_SURF_DIM_2D,.format=formats[im->format],
        .width=im->width,.height=im->height,.depth=dimension==NM_3D ? layers : 1,.levels=1,
        .array_len=dimension==NM_3D ? 1 : layers,.samples=1,
        .usage=usage,.row_pitch_B=im->pitch,
        .tiling_flags=im->tile4 ? ISL_TILING_4_BIT : ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(dev,&surf,&info) || surf.row_pitch_B!=im->pitch ||
        surf.size_B>im->memory.bytes || im->memory.va%surf.alignment_B) return NM_LAYOUT;
    struct isl_view view={.usage=usage,.format=surf.format,.levels=1,.array_len=layers,
                          .swizzle=ISL_SWIZZLE_IDENTITY};
    unsigned offset=(vertex ? VS_STATES : STATES)+64*slot;
    ((uint32_t *)(state+(vertex ? VS_TABLE : TABLE)))[slot]=offset;
    isl_surf_fill_state(dev,state+offset,.surf=&surf,.view=&view,.address=im->memory.va,.mocs=2);
    return NM_OK;
}

static nm_status bind_stage(struct isl_device *dev, uint8_t *mem, const nm_stage_layout *l,
                            const nm_resources *b, unsigned stage, uint64_t end) {
    uint8_t *state=mem+STATE;
    if (l->pointer_table!=BASE+POINTERS+256*stage || l->table_count>20 || l->sampler_count>16)
        return NM_LAYOUT;
    for (unsigned i=0;i<31;i++) if (l->buffers[i].access) {
        nm_range buf=b->buffers[i];
        nm_status s=check(buf,buf.va<BASE+RT ? BASE+RT : end,l->buffers[i].size,l->buffers[i].alignment);
        if (s) return s;
        memcpy(mem+POINTERS+256*stage+8*i,&b->buffers[i].va,8);
    }
    for (unsigned i=0;i<16;i++) {
        const nm_texture_info *t=l->textures+i;
        if (t->access) {
            if (t->access==NM_RW) return NM_UNSUPPORTED;
            nm_status s=image_state(dev,state,b->textures+i,t->bti,
                t->access==NM_READ ? ISL_SURF_USAGE_TEXTURE_BIT : ISL_SURF_USAGE_STORAGE_BIT,end,
                t->dimension,t->dimension==NM_CUBE && t->sampled,stage==0);
            if (s) return s;
        }
        if (!(l->sampler_mask & (1u<<i))) continue;
        if (!b->samplers[i]) return NM_MISSING;
        if ((unsigned)b->samplers[i]>NM_LINEAR) return NM_UNSUPPORTED;
        bool linear=b->samplers[i]==NM_LINEAR;
        GFX125_SAMPLER_STATE_pack(NULL,state+(stage ? SAMPLER : VS_SAMPLERS)+16*i,&(struct GFX125_SAMPLER_STATE){
            .MinModeFilter=linear ? MAPFILTER_LINEAR : MAPFILTER_NEAREST,
            .MagModeFilter=linear ? MAPFILTER_LINEAR : MAPFILTER_NEAREST,
            .UAddressMinFilterRoundingEnable=linear,.UAddressMagFilterRoundingEnable=linear,
            .VAddressMinFilterRoundingEnable=linear,.VAddressMagFilterRoundingEnable=linear,
            .TCXAddressControlMode=TCM_CLAMP,.TCYAddressControlMode=TCM_CLAMP,.TCZAddressControlMode=TCM_CLAMP});
    }
    return NM_OK;
}

static bool rect_ok(nm_rect v, unsigned w, unsigned h) {
    return v.width && v.height && v.x<w && v.y<h && v.width<=w-v.x && v.height<=h-v.y;
}

static nm_status render(uint8_t *mem, const nm_pipeline *pipeline, const nm_bindings *b,
                        struct isl_device *device, size_t *bytes) {
    const nm_render_program *p=&pipeline->graphics;
    const nm_pipeline_reflection *r=&pipeline->reflection;
    const nm_stage_layout *fs=&r->stages[1];
    const unsigned mocs=2;
    uint8_t *state=mem+STATE;
    unsigned w=b->color_attachments[0].width,h=b->color_attachments[0].height;
    if (!p->validated || !p->vs_code || !p->fs_code || !p->fs.dispatch_16 ||
        p->vs.base.base.total_scratch || p->fs.base.total_scratch ||
        p->vs.base.base.program_size>4096 || p->fs.base.program_size>4096 ||
        p->fs.prog_offset_16>=p->fs.base.program_size || p->fs.prog_offset_16%64 ||
        p->fs.num_varying_inputs>2 || p->vs.uses_instanceid ||
        (p->vs.uses_vertexid && r->attribute_mask) || !r->colors || r->colors>4)
        return NM_UNSUPPORTED;
    for (unsigned i=0;i<p->fs.num_varying_inputs;i++)
        if (p->vs.base.vue_map.varying_to_slot[VARYING_SLOT_VAR0+i]!=(int)i+2 ||
            p->fs.urb_setup[VARYING_SLOT_VAR0+i]!=(int)i) return NM_LAYOUT;
    for (unsigned i=0;i<r->colors;i++) {
        const nm_image *im=b->color_attachments+i;
        nm_status s=image_state(device,state,im,i,ISL_SURF_USAGE_RENDER_TARGET_BIT,
                                BASE+RT+r->colors*RT_BYTES,NM_2D,false,false);
        if (s) return s;
        if (im->width!=w || im->height!=h) return NM_LAYOUT;
        GFX125_BLEND_STATE_ENTRY_pack(NULL,state+BLEND+4+8*i,&(struct GFX125_BLEND_STATE_ENTRY){
            .ColorBufferBlendEnable=b->blend,.ColorClampRange=COLORCLAMP_RTFORMAT,
            .PreBlendColorClampEnable=true,.PostBlendColorClampEnable=true,
            .SourceBlendFactor=BLENDFACTOR_SRC_ALPHA,.DestinationBlendFactor=BLENDFACTOR_INV_SRC_ALPHA,
            .SourceAlphaBlendFactor=BLENDFACTOR_SRC_ALPHA,.DestinationAlphaBlendFactor=BLENDFACTOR_INV_SRC_ALPHA});
    }
    nm_rect v=b->viewport,c=b->scissor;
    if (!rect_ok(v,w,h) || !rect_ok(c,w,h) || (unsigned)b->cull>NM_BACK ||
        b->vertices<3 || b->vertices>65536) return NM_RANGE;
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
    uint32_t *dw=render_setup((uint32_t *)mem,p,false);
    const nm_stage_layout *vs=r->stages;
    if (vs->table_count>r->colors) EMIT(3DSTATE_BINDING_TABLE_POINTERS_VS,.PointertoVSBindingTable=VS_TABLE);
    if (vs->sampler_count) EMIT(3DSTATE_SAMPLER_STATE_POINTERS_VS,.PointertoVSSamplerState=VS_SAMPLERS);
    if (fs->sampler_count) EMIT(3DSTATE_SAMPLER_STATE_POINTERS_PS,.PointertoPSSamplerState=SAMPLER);
    EMIT(3DSTATE_SCISSOR_STATE_POINTERS,.ScissorRectPointer=CLIP_RECT);
    EMIT(3DSTATE_DRAWING_RECTANGLE,.ClippedDrawingRectangleXMax=w-1,.ClippedDrawingRectangleYMax=h-1);
    EMIT(3DSTATE_SAMPLE_PATTERN,._1xSample0XOffset=.5f,._1xSample0YOffset=.5f);
    EMIT(3DSTATE_MULTISAMPLE);
    EMIT(3DSTATE_SAMPLE_MASK,.SampleMask=1);
    if (r->stencil) {
        nm_status err=check(b->stencil,BASE+RT,SIDE*SIDE,4096);
        if (err) return err;
        if (w!=SIDE || h!=SIDE) return NM_LAYOUT;
        struct isl_device dev=*device;
        struct isl_surf s;
        if (RT < Z_OFFSET + SIDE * SIDE ||
            !isl_surf_init_s(&dev,&s,&(struct isl_surf_init_info){
                .dim=ISL_SURF_DIM_2D, .format=ISL_FORMAT_R8_UINT, .width=SIDE, .height=SIDE,
                .depth=1, .levels=1, .array_len=1, .samples=1,
                .usage=ISL_SURF_USAGE_STENCIL_BIT, .tiling_flags=ISL_TILING_4_BIT}) ||
            s.tiling != ISL_TILING_4 || s.row_pitch_B != SIDE || s.size_B != SIDE * SIDE ||
            (b->stencil.va) % s.alignment_B ||
            dev.ds.size != 4 * (GFX125_3DSTATE_DEPTH_BUFFER_length + GFX125_3DSTATE_STENCIL_BUFFER_length +
                GFX125_3DSTATE_HIER_DEPTH_BUFFER_length + GFX125_3DSTATE_CLEAR_PARAMS_length)) return NM_LAYOUT;
        struct isl_view view = {.format=s.format,.usage=ISL_SURF_USAGE_STENCIL_BIT,.levels=1,.array_len=1};
        isl_emit_depth_stencil_hiz(&dev,dw,.stencil_surf=&s,.view=&view,
            .stencil_address=b->stencil.va,.mocs=mocs);
        dw += dev.ds.size/4;
        EMIT(3DSTATE_WM_DEPTH_STENCIL,.StencilTestEnable=true,.StencilTestFunction=COMPAREFUNCTION_EQUAL,
             .StencilReferenceValue=b->stencil_reference,.StencilTestMask=255);
    } else if (r->depth) {
        nm_status s=check(b->depth,BASE+RT,RT_BYTES,4096);
        if (s) return s;
        if (w!=SIDE || h!=SIDE) return NM_LAYOUT;
        struct isl_device dev=*device;
        struct isl_surf z;
        if (!isl_surf_init_s(&dev, &z, &(struct isl_surf_init_info){.dim = ISL_SURF_DIM_2D, .format = ISL_FORMAT_R32_FLOAT,
                .width = SIDE, .height = SIDE, .depth = 1, .levels = 1, .array_len = 1,
                .samples = 1, .usage = ISL_SURF_USAGE_DEPTH_BIT, .tiling_flags = ISL_TILING_4_BIT}) ||
            z.tiling != ISL_TILING_4 || z.row_pitch_B != SIDE * 4 || z.size_B != RT_BYTES ||
            b->depth.va % z.alignment_B ||
            dev.ds.size != 4 * (GFX125_3DSTATE_DEPTH_BUFFER_length + GFX125_3DSTATE_STENCIL_BUFFER_length +
                GFX125_3DSTATE_HIER_DEPTH_BUFFER_length + GFX125_3DSTATE_CLEAR_PARAMS_length)) return NM_LAYOUT;
        struct isl_view view = {.format = z.format, .usage = ISL_SURF_USAGE_DEPTH_BIT,
                                .levels = 1, .array_len = 1};
        isl_emit_depth_stencil_hiz(&dev, dw, .depth_surf = &z, .view = &view,
            .depth_address = b->depth.va, .mocs = mocs, .depth_clear_value = 1.0f);
        dw += dev.ds.size / 4;
        EMIT(3DSTATE_WM_DEPTH_STENCIL, .DepthTestEnable = true, .DepthBufferWriteEnable = true,
             .DepthTestFunction = COMPAREFUNCTION_LESS);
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
            nm_status s=check(buf,BASE+RT,(uint64_t)(b->vertices-1)*a.stride+a.offset+4*a.components,4);
            if (s) return s;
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
                .SourceElementFormat=formats[a.components-1],.Component0Control=VFCOMP_STORE_SRC,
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
             .InstanceIDEnable = false);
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
    // Enabling ForceMultisampling here loses partial coverage on 7D55.
    EMIT(3DSTATE_RASTER, .CullMode = culls[b->cull], .APIMode = DX101, .DXMultisampleRasterizationEnable = false,
         .ForceMultisampling = false, .ScissorRectangleEnable = true,
         .ViewportZNearClipTestEnable = true, .ViewportZFarClipTestEnable = true);
    EMIT(3DSTATE_SBE, .NumberofSFOutputAttributes = p->fs.num_varying_inputs,
         .AttributeActiveComponentFormat = {ACTIVE_COMPONENT_XYZW, ACTIVE_COMPONENT_XYZW},
         .ForceVertexURBEntryReadLength = true, .VertexURBEntryReadLength = 1,
         .ForceVertexURBEntryReadOffset = true, .VertexURBEntryReadOffset = 1, .ConstantInterpolationEnable = p->fs.flat_inputs);
    EMIT(3DSTATE_WM, .EarlyDepthStencilControl=r->early_fragment_tests ? EDSC_PREPS : EDSC_NORMAL,
         .BarycentricInterpolationMode = p->fs.barycentric_interp_modes,
         .ForceThreadDispatchEnable = ForceON);
    EMIT(3DSTATE_PS, .KernelStartPointer0 = FS_OFFSET - VS_OFFSET + p->fs.prog_offset_16,
         ._16PixelDispatchEnable = true, .BindingTableEntryCount = fs->table_count,
         .SamplerCount = (fs->sampler_count+3)/4,
         .VectorMaskEnable = p->fs.uses_vmask, .MaximumNumberofThreadsPerPSD = p->ps_threads - 1,
         .DispatchGRFStartRegisterForConstantSetupData0 = p->fs.dispatch_grf_start_reg_16);
    EMIT(3DSTATE_PS_EXTRA, .PixelShaderValid = true, .AttributeEnable = p->fs.num_varying_inputs != 0,
         .PixelShaderUsesSourceDepth = p->fs.uses_src_depth,
         .PixelShaderUsesSourceW = p->fs.uses_src_w,
         .PixelShaderRequiresSourceDepthandorWPlaneCoefficients = p->fs.uses_depth_w_coefficients,
         .PixelShaderKillsPixel = p->fs.uses_kill);
    EMIT(3DSTATE_PS_BLEND, .HasWriteableRT = true, .ColorBufferBlendEnable = b->blend,
         .SourceBlendFactor = BLENDFACTOR_SRC_ALPHA,
         .DestinationBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
         .SourceAlphaBlendFactor = BLENDFACTOR_SRC_ALPHA,
         .DestinationAlphaBlendFactor = BLENDFACTOR_INV_SRC_ALPHA);
    EMIT(3DPRIMITIVE,.PrimitiveTopologyType=b->strip ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST,
         .VertexCountPerInstance=b->vertices,.InstanceCount=1);
    EMIT(PIPE_CONTROL,.CommandStreamerStallEnable=true,.RenderTargetCacheFlushEnable=true,
         .DepthCacheFlushEnable=r->depth || r->stencil,.TileCacheFlushEnable=true,.DCFlushEnable=true,
         .PostSyncOperation=WriteImmediateData,.Address=BASE+SYNC+8,.ImmediateData=POST);
    EMIT(MI_BATCH_BUFFER_END);
    *bytes=(uint8_t *)dw-mem;
    return NM_OK;
}

nm_status nm_encode(const nm_pipeline *p, const nm_bindings *b, void *arena, size_t capacity,
                    size_t *bytes) {
    if (!bytes) return NM_INVALID;
    *bytes=0;
    if (!p || !b || !arena || (uintptr_t)arena%8 || capacity<RT) return NM_INVALID;
    uint8_t *mem=arena;
    memset(mem,0,FIRST_DATA);
    const nm_pipeline_reflection *r=&p->reflection;
    struct intel_device_info info={0};
    if (!intel_get_device_info_for_build(0x7d55,&info)) return NM_UNSUPPORTED;
    info.mem_alignment=4096;
    struct isl_device dev={0};
    isl_device_init(&dev,&info);
    for (unsigned i=r->compute ? 2 : 0;i<(r->compute ? 3u : 2u);i++) {
        nm_status s=bind_stage(&dev,mem,r->stages+i,b->stages+i,i,BASE+RT+RT_BYTES);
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
        cs->prog_offset%64 || cs->shared_bytes>1024) return NM_UNSUPPORTED;
    uint64_t invocations=cs->local_size[0];
    for (unsigned i=0;i<3;i++) {
        if (!b->groups[i] || b->groups[i]>65535) return NM_RANGE;
        invocations*=b->groups[i];
    }
    if (invocations>UINT32_MAX) return NM_RANGE;
    uint32_t *grid=(uint32_t *)(mem+POINTERS+3*256);
    for (unsigned i=0;i<3;i++) {
        grid[i]=b->groups[i];
        grid[4+i]=b->groups[i]*cs->local_size[i];
    }
    memcpy(mem+VS_OFFSET,cs->binary,cs->binary_size);
    const nm_stage_layout *l=r->stages+2;
    *bytes=emit_compute_layout(arena,cs,BASE+VS_OFFSET,0,0,0,BASE+SYNC+8,
        b->groups[0],b->groups[1],BASE+STATE,b->groups[2],0,l->table_count,l->sampler_count);
    return *bytes ? NM_OK : NM_LAYOUT;
}
