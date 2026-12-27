// SPDX-License-Identifier: MIT
#pragma once
#include "intel/isl/isl.h"
#include "indirect.h"

#include "surface_layout.h"

#define EMIT(cmd, ...) do { \
    struct GFX125_##cmd packet = { GFX125_##cmd##_header, __VA_ARGS__ }; \
    GFX125_##cmd##_pack(NULL, dw, &packet); \
    dw += GFX125_##cmd##_length; \
} while (0)

static bool surface(struct isl_device *dev, uint8_t *state, unsigned offset,
                    enum isl_format format, bool tiled, bool source, unsigned mocs, level_writer fill_level) {
    bool mip = fill_level != NULL;
    unsigned bpp = format == ISL_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
    unsigned side = source ? TEX_SIDE : SIDE;
    unsigned address = offset == SECOND_SURFACE ? RT + RT_BYTES : offset == UPPER_SOURCE ? UPPER_TEX : source ? TEX : RT;
    isl_surf_usage_flags_t usage = source ? ISL_SURF_USAGE_TEXTURE_BIT :
                                            ISL_SURF_USAGE_RENDER_TARGET_BIT;
    struct isl_surf surf;
    struct isl_surf_init_info info = {.dim = ISL_SURF_DIM_2D, .format = format,
        .width = side, .height = source ? side : RT_HEIGHT, .depth = 1, .levels = mip ? 2 : 1, .array_len = 1,
        .samples = 1, .usage = usage, .row_pitch_B = side * bpp,
        .tiling_flags = tiled ? ISL_TILING_4_BIT : ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(dev, &surf, &info))
        return false;
    printf("ISL format=%u tiling=%u pitch=%u size=%llu alignment=%u\n",
           format, surf.tiling, surf.row_pitch_B, (unsigned long long)surf.size_B, surf.alignment_B);
    if (surf.row_pitch_B != side * bpp || surf.size_B > (mip ? RT-TEX : side * info.height * bpp) ||
        (BASE + address) % surf.alignment_B ||
        surf.tiling != (tiled ? ISL_TILING_4 : ISL_TILING_LINEAR)) return false;
    if (mip) {
        // Linear images share one row pitch. Resolve each origin through ISL.
        for (unsigned l=0; l<2; l++) {
            uint64_t off;
            uint32_t ox, oy;
            isl_surf_get_image_offset_B_tile_sa(&surf,l,0,0,&off,&ox,&oy);
            unsigned n = side >> l;
            if (ox || oy || off % 8 || off > surf.size_B ||
                (n-1)*surf.row_pitch_B + n*bpp > surf.size_B-off) return false;
            fill_level(state-STATE+address+off,surf.row_pitch_B,n,l);
        }
    }
    struct isl_view view = {.usage = usage, .format = format, .levels = info.levels,
                            .array_len = 1, .swizzle = ISL_SWIZZLE_IDENTITY};
    isl_surf_fill_state(dev, state + offset, .surf = &surf, .view = &view,
                        .address = BASE + address, .mocs = mocs);
    return true;
}

static bool multisample_surface(struct isl_device *dev, uint8_t *state, bool read, unsigned mocs) {
    struct isl_surf surf;
    struct isl_surf_init_info info = {.dim=ISL_SURF_DIM_2D, .format=ISL_FORMAT_B8G8R8A8_UNORM,
        .width=SIDE,.height=SIDE,.depth=1,.levels=1,.array_len=1,.samples=4,
        .usage=ISL_SURF_USAGE_TEXTURE_BIT | ISL_SURF_USAGE_RENDER_TARGET_BIT,
        .tiling_flags=ISL_TILING_4_BIT};
    // Gfx12.5 NumberofMultisamples > 1 requires Tile64 (isl_gfx12.c).
    if (isl_surf_init_s(dev,&surf,&info)) return false;
    info.tiling_flags = ISL_TILING_64_BIT;
    if (!isl_surf_init_s(dev,&surf,&info) || surf.tiling != ISL_TILING_64 ||
        surf.msaa_layout != ISL_MSAA_LAYOUT_ARRAY || surf.size_B != 4 * RT_BYTES ||
        Z_OFFSET + surf.size_B > RT || (BASE + Z_OFFSET) % surf.alignment_B) return false;
    struct isl_view view = {.usage=read ? ISL_SURF_USAGE_TEXTURE_BIT : ISL_SURF_USAGE_RENDER_TARGET_BIT,
        .format=info.format,.levels=1,.array_len=1,.swizzle=ISL_SWIZZLE_IDENTITY};
    isl_surf_fill_state(dev,state + (read ? SOURCE : SURFACE),.surf=&surf,.view=&view,
                        .address=BASE+Z_OFFSET,.mocs=mocs);
    printf("4x BGRA8 Tile64 ARRAY pitch=%u size=%llu\n",surf.row_pitch_B,(unsigned long long)surf.size_B);
    return true;
}

static inline bool array_surface(struct isl_device *dev, uint8_t *state, bool write) {
    struct isl_surf surf;
    struct isl_surf_init_info init = {.dim=ISL_SURF_DIM_2D,.format=ISL_FORMAT_B8G8R8A8_UNORM,
        .width=TEX_SIDE,.height=TEX_SIDE,.depth=1,.levels=1,.array_len=4,.samples=1,
        .usage=ISL_SURF_USAGE_STORAGE_BIT | ISL_SURF_USAGE_TEXTURE_BIT,
        .row_pitch_B=TEX_SIDE*4,.tiling_flags=ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(dev,&surf,&init) || surf.row_pitch_B!=TEX_SIDE*4 ||
        surf.size_B>RT-TEX || (BASE+TEX)%surf.alignment_B) return false;
    struct isl_view view = {.usage=write ? ISL_SURF_USAGE_STORAGE_BIT : ISL_SURF_USAGE_TEXTURE_BIT,
        .format=surf.format,.levels=1,.array_len=4,.swizzle=ISL_SWIZZLE_IDENTITY};
    isl_surf_fill_state(dev,state,.surf=&surf,.view=&view,.address=BASE+TEX,.mocs=2);
    printf("ISL array layers=4 pitch=%u size=%llu\n",surf.row_pitch_B,surf.size_B);
    return true;
}

static inline bool volume_surface(struct isl_device *dev, uint8_t *state, bool cube, bool write) {
    struct isl_surf surf;
    struct isl_surf_init_info init = {
        .dim=cube ? ISL_SURF_DIM_2D : ISL_SURF_DIM_3D,.format=ISL_FORMAT_B8G8R8A8_UNORM,
        .width=TEX_SIDE,.height=TEX_SIDE,.depth=cube ? 1 : 8,.levels=1,.array_len=cube ? 6 : 1,.samples=1,
        .usage=ISL_SURF_USAGE_STORAGE_BIT | ISL_SURF_USAGE_TEXTURE_BIT | (cube ? ISL_SURF_USAGE_CUBE_BIT : 0),
        .row_pitch_B=TEX_SIDE*4,.tiling_flags=ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(dev,&surf,&init) || surf.size_B>RT-TEX || (BASE+TEX)%surf.alignment_B) return false;
    // For 3D typed writes ISL takes RenderTargetViewExtent from the view,
    // even though the backing surface itself has only one array element.
    struct isl_view view = {.usage=write ? ISL_SURF_USAGE_STORAGE_BIT : ISL_SURF_USAGE_TEXTURE_BIT,
        .format=surf.format,.levels=1,.array_len=cube ? 6 : 8,.swizzle=ISL_SWIZZLE_IDENTITY};
    if (cube && !write) {
        *(uint32_t *)(state+TABLE+8)=SECOND_SURFACE;
        isl_surf_fill_state(dev,state+SECOND_SURFACE,.surf=&surf,.view=&view,.address=BASE+TEX,.mocs=2);
        view.usage |= ISL_SURF_USAGE_CUBE_BIT;
    }
    isl_surf_fill_state(dev,state+(write ? SURFACE : SOURCE),.surf=&surf,.view=&view,.address=BASE+TEX,.mocs=2);
    printf("ISL %s pitch=%u size=%llu\n",cube?"cube":"3D",surf.row_pitch_B,surf.size_B);
    return true;
}

enum scene_kind { LOCAL, VOLUME, CUBE, ARRAY_DIRECT, ARRAY_INDIRECT, EDGE, RESOLVE, GLASS, SKYLIGHT, PRIMITIVES, BLUR, VBUF, STENCIL, QC_FX, QC_AXIAL, QC_EDR, HDR_MIP, YUV8, YUV10, OLED_LAYERS, QC_FLOAT, QC_UINT };

// Both planes share one USERPTR mapping immediately after the destination.
// Deliberately pad the pitches differently and leave a page between planes.
static unsigned yuv_pitch(bool ten, unsigned plane) {
    return VIDEO_W * (ten ? 2 : 1) + 64 * (plane+1);
}

static unsigned chroma_offset(bool ten) { return ((VIDEO_H*yuv_pitch(ten,0)+4095)&~4095u)+4096; }

static bool two_inputs(enum scene_kind kind) {
    return kind==YUV8 || kind==YUV10 || kind==OLED_LAYERS;
}

static bool input_views(struct isl_device *dev, uint8_t *state, enum scene_kind kind, unsigned mocs) {
    bool ten=kind==YUV10;
    for (unsigned i=0; i<2; i++) {
        unsigned side=VIDEO_W>>i, rows=VIDEO_H>>i, pitch=yuv_pitch(ten,i), off=i ? chroma_offset(ten) : 0;
        enum isl_format fmt = ten ? (i ? ISL_FORMAT_R16G16_UNORM : ISL_FORMAT_R16_UNORM) :
                                    (i ? ISL_FORMAT_R8G8_UNORM : ISL_FORMAT_R8_UNORM);
        unsigned base=BASE+RT+RT_BYTES;
        if (kind==OLED_LAYERS) {
            side=SIDE;
            rows=RT_HEIGHT;
            pitch=SIDE*4;
            base+=i*RT_BYTES;
            off=0;
            fmt=ISL_FORMAT_R10G10B10A2_UNORM;
        }
        struct isl_surf surf;
        struct isl_surf_init_info init = {.dim=ISL_SURF_DIM_2D,.format=fmt,.width=side,.height=rows,
            .depth=1,.levels=1,.array_len=1,.samples=1,.usage=ISL_SURF_USAGE_TEXTURE_BIT,
            .row_pitch_B=pitch,.tiling_flags=ISL_TILING_LINEAR_BIT};
        unsigned addr=base+off;
        if (!isl_surf_init_s(dev,&surf,&init) || surf.row_pitch_B!=pitch ||
            surf.size_B > rows*pitch || off+rows*pitch>RT_BYTES || addr%surf.alignment_B) return false;
        struct isl_view view={.usage=ISL_SURF_USAGE_TEXTURE_BIT,.format=fmt,.levels=1,
                              .array_len=1,.swizzle=ISL_SWIZZLE_IDENTITY};
        unsigned slot=i ? UPPER_SOURCE : SOURCE;
        *(uint32_t *)(state+TABLE+4*(1+i))=slot;
        isl_surf_fill_state(dev,state+slot,.surf=&surf,.view=&view,.address=addr,.mocs=mocs);
    }
    return true;
}

static size_t build_batch(uint8_t *mem, const nm_render_program *p, bool tiled, enum scene_kind kind, const nm_render_program *upper, level_writer fill_level) {
    if ((kind == HDR_MIP) != (fill_level != NULL)) return 0;
    bool dual = two_inputs(kind);
    bool ten_bit_scale = kind==YUV10 && VIDEO_W != SIDE;
    bool mrt = kind == PRIMITIVES, blur = kind == BLUR;
    bool fetch = kind == VBUF || kind == QC_FX || (kind == QC_AXIAL || kind == QC_EDR);
    if (fetch != p->vertex_fetch) return 0;
    bool stencil = kind == STENCIL;
    bool ms = kind == EDGE, resolve = kind == RESOLVE, glass = kind == GLASS;
    bool array = kind==ARRAY_DIRECT || kind==ARRAY_INDIRECT;
    bool quad = kind==VOLUME || kind==CUBE || array || resolve || glass || kind >= QC_FX || blur || stencil, integer = kind == QC_UINT;
    uint32_t *dw = (uint32_t *)(mem + BATCH);
    uint8_t *state = mem + STATE;
    const unsigned mocs = 2; // MTL internal WB
    struct isl_device dev = {0};
    isl_device_init(&dev, p->dev);
    *(uint32_t *)(state + TABLE) = SURFACE;
    if (ms) {
        if (!multisample_surface(&dev,state,false,mocs)) return 0;
    } else if (!surface(&dev, state, SURFACE, RT_BPP == 8 ? ISL_FORMAT_R16G16B16A16_FLOAT : tiled ? ISL_FORMAT_R10G10B10A2_UNORM :
                 ISL_FORMAT_B8G8R8A8_UNORM, tiled, false, mocs, NULL)) return 0;
    if (mrt) {
        if (tiled || upper || p->sampled || RT < Z_OFFSET + RT_BYTES) return 0;
        *(uint32_t *)(state + TABLE + 4) = SECOND_SURFACE;
        if (!surface(&dev,state,SECOND_SURFACE,ISL_FORMAT_B8G8R8A8_UNORM,false,false,mocs,NULL)) return 0;
    }
    if (upper) {
        uint32_t *table = (uint32_t *)(state + UPPER_TABLE);
        table[0] = SURFACE;
        table[1] = UPPER_SOURCE;
        if (!surface(&dev,state,UPPER_SOURCE,ISL_FORMAT_R8G8B8A8_UNORM,false,true,mocs,NULL)) return 0;
    }
    if (p->sampled) {
        *(uint32_t *)(state + TABLE + 4) = SOURCE;
        if (dual) {
            if (!input_views(&dev,state,kind,mocs)) return 0;
        } else if (kind==VOLUME || kind==CUBE) {
            if (!volume_surface(&dev,state,kind==CUBE,false)) return 0;
        } else if (array) {
            if (!array_surface(&dev,state+SOURCE,false)) return 0;
        } else if (resolve) {
            if (!multisample_surface(&dev,state,true,mocs)) return 0;
        } else if (!surface(&dev, state, SOURCE, kind == HDR_MIP ? ISL_FORMAT_R16G16B16A16_FLOAT : integer ? ISL_FORMAT_R8G8B8A8_UINT : ISL_FORMAT_R8G8B8A8_UNORM, false, true, mocs, fill_level))
            return 0;
        bool linear = ten_bit_scale || glass || blur || kind == QC_FX || RT_BPP == 8;
        GFX125_SAMPLER_STATE_pack(NULL, state + SAMPLER, &(struct GFX125_SAMPLER_STATE){
            .MinModeFilter = linear ? MAPFILTER_LINEAR : MAPFILTER_NEAREST,
            .MagModeFilter = linear ? MAPFILTER_LINEAR : MAPFILTER_NEAREST,
            .MipModeFilter = kind == HDR_MIP ? MIPFILTER_LINEAR : MIPFILTER_NONE,
            .MaxLOD = kind == HDR_MIP ? 1.0f : 0.0f,
            .NonnormalizedCoordinateEnable = blur,
            .UAddressMinFilterRoundingEnable = linear, .UAddressMagFilterRoundingEnable = linear,
            .VAddressMinFilterRoundingEnable = linear, .VAddressMagFilterRoundingEnable = linear,
            .TCXAddressControlMode = TCM_CLAMP, .TCYAddressControlMode = TCM_CLAMP,
            .TCZAddressControlMode = TCM_CLAMP,
        });
        if (glass) {
            if (RT < UPPER_TEX + TEX_SIDE*TEX_SIDE*8 ||
                !surface(&dev,state,UPPER_SOURCE,ISL_FORMAT_R16G16B16A16_FLOAT,false,true,mocs,NULL)) return 0;
            *(uint32_t *)(state+TABLE+8) = UPPER_SOURCE;
            // Both constexpr samplers use a single mip level in this scene.
            const unsigned stride = 4 * GFX125_SAMPLER_STATE_length;
            memcpy(state+SAMPLER+stride,state+SAMPLER,stride);
        }
        GFX125_BLEND_STATE_ENTRY_pack(NULL, state + BLEND + 4 * GFX125_BLEND_STATE_length,
            &(struct GFX125_BLEND_STATE_ENTRY){
                .ColorBufferBlendEnable = !blur && !resolve && !glass && !dual && RT_BPP == 4, .ColorClampRange = COLORCLAMP_RTFORMAT,
                .PreBlendColorClampEnable = RT_BPP == 4, .PostBlendColorClampEnable = RT_BPP == 4,
                .SourceBlendFactor = BLENDFACTOR_SRC_ALPHA,
                .DestinationBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
                .SourceAlphaBlendFactor = BLENDFACTOR_SRC_ALPHA,
                .DestinationAlphaBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
            });
    }
    GFX125_SF_CLIP_VIEWPORT_pack(NULL, state + VIEW, &(struct GFX125_SF_CLIP_VIEWPORT){
        .ViewportMatrixElementm00 = SIDE/2, .ViewportMatrixElementm11 = -RT_HEIGHT/2,
        .ViewportMatrixElementm22 = 1, .ViewportMatrixElementm30 = SIDE/2,
        .ViewportMatrixElementm31 = RT_HEIGHT/2, .XMaxViewPort = SIDE-1, .YMaxViewPort = RT_HEIGHT-1,
        .XMinClipGuardband = -1, .YMinClipGuardband = -1,
        .XMaxClipGuardband = 1, .YMaxClipGuardband = 1,
    });
    GFX125_CC_VIEWPORT_pack(NULL, state + CC, &(struct GFX125_CC_VIEWPORT){.MaximumDepth = 1});

    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
         .DepthCacheFlushEnable = true, .DCFlushEnable = true);
    EMIT(PIPELINE_SELECT, .PipelineSelection = _3D, .MaskBits = 3);
#ifdef NM_OLED
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true,
         .PostSyncOperation = WriteTimestamp, .Address = BASE + SYNC + 16);
#endif
    EMIT(STATE_BASE_ADDRESS,
         .GeneralStateBaseAddressModifyEnable = true, .GeneralStateMOCS = mocs,
         .StatelessDataPortAccessMOCS = 10, .L1CacheControl = L1CC_WB,
         .SurfaceStateBaseAddressModifyEnable = true, .SurfaceStateMOCS = mocs,
         .SurfaceStateBaseAddress = BASE + STATE,
         .DynamicStateBaseAddressModifyEnable = true, .DynamicStateMOCS = mocs,
         .DynamicStateBaseAddress = BASE + STATE,
         .IndirectObjectBaseAddressModifyEnable = true, .IndirectObjectMOCS = mocs,
         .InstructionBaseAddressModifyEnable = true, .InstructionMOCS = mocs,
         .InstructionBaseAddress = BASE + VS_OFFSET,
         .GeneralStateBufferSizeModifyEnable = true, .GeneralStateBufferSize = 0xfffff,
         .DynamicStateBufferSizeModifyEnable = true, .DynamicStateBufferSize = 1,
         .IndirectObjectBufferSizeModifyEnable = true, .IndirectObjectBufferSize = 1,
         .InstructionBuffersizeModifyEnable = true, .InstructionBufferSize = upper ? (UPPER_FS + 4096 - VS_OFFSET)/4096 : (STATE - VS_OFFSET)/4096,
         .BindlessSurfaceStateMOCS = mocs, .BindlessSamplerStateMOCS = mocs);
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .StateCacheInvalidationEnable = true,
         .InstructionCacheInvalidateEnable = true, .TextureCacheInvalidationEnable = true);
    EMIT(3DSTATE_BINDING_TABLE_POOL_ALLOC, .MOCS = mocs,
         .BindingTablePoolBaseAddress = BASE + STATE, .BindingTablePoolBufferSize = 1);
    EMIT(3DSTATE_MESH_CONTROL);
    EMIT(3DSTATE_TASK_CONTROL);
    for (unsigned i = 0; i < 4; i++) {
        struct GFX125_3DSTATE_PUSH_CONSTANT_ALLOC_VS alloc = {
            GFX125_3DSTATE_PUSH_CONSTANT_ALLOC_VS_header,
            .ConstantBufferOffset = i * (p->push_kb / 4), .ConstantBufferSize = p->push_kb / 4,
        };
        alloc._3DCommandSubOpcode += i;
        GFX125_3DSTATE_PUSH_CONSTANT_ALLOC_VS_pack(NULL, dw, &alloc);
        dw += GFX125_3DSTATE_PUSH_CONSTANT_ALLOC_VS_length;
    }
    // MTL Wa_18022330953: empty constant update immediately after allocation.
    EMIT(3DSTATE_CONSTANT_ALL, .ShaderUpdateEnable = 31, .MOCS = mocs);
    for (unsigned i = 0; i < 4; i++) {
        struct GFX125_3DSTATE_URB_ALLOC_VS urb = {
            GFX125_3DSTATE_URB_ALLOC_VS_header,
            .VSURBEntryAllocationSize = p->urb.size[i] - 1,
            .VSURBStartingAddressSlice0 = p->urb.start[i],
            .VSURBStartingAddressSliceN = p->urb.start[i],
            .VSNumberofURBEntriesSlice0 = p->urb.entries[i],
            .VSNumberofURBEntriesSliceN = p->urb.entries[i],
        };
        urb._3DCommandSubOpcode += i;
        GFX125_3DSTATE_URB_ALLOC_VS_pack(NULL, dw, &urb);
        dw += GFX125_3DSTATE_URB_ALLOC_VS_length;
    }
    EMIT(3DSTATE_URB_ALLOC_MESH);
    EMIT(3DSTATE_URB_ALLOC_TASK);
    EMIT(3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP, .SFClipViewportPointer = VIEW);
    EMIT(3DSTATE_VIEWPORT_STATE_POINTERS_CC, .CCViewportPointer = CC);
    EMIT(3DSTATE_BLEND_STATE_POINTERS, .BlendStatePointerValid = true, .BlendStatePointer = BLEND);
    EMIT(3DSTATE_BINDING_TABLE_POINTERS_PS, .PointertoPSBindingTable = TABLE);
    if (p->sampled) EMIT(3DSTATE_SAMPLER_STATE_POINTERS_PS, .PointertoPSSamplerState = SAMPLER);
    EMIT(3DSTATE_DRAWING_RECTANGLE, .ClippedDrawingRectangleXMax = SIDE - 1,
         .ClippedDrawingRectangleYMax = RT_HEIGHT - 1);
    EMIT(3DSTATE_SAMPLE_PATTERN, ._1xSample0XOffset = 0.5f, ._1xSample0YOffset = 0.5f,
         ._4xSample0XOffset=0.375f, ._4xSample0YOffset=0.125f,
         ._4xSample1XOffset=0.875f, ._4xSample1YOffset=0.375f,
         ._4xSample2XOffset=0.125f, ._4xSample2YOffset=0.625f,
         ._4xSample3XOffset=0.625f, ._4xSample3YOffset=0.875f);
    EMIT(3DSTATE_MULTISAMPLE, .NumberofMultisamples = ms ? 2 : 0);
    EMIT(3DSTATE_SAMPLE_MASK, .SampleMask = ms ? 15 : 1);
    if (stencil) {
        struct isl_surf s;
        if (RT < Z_OFFSET + SIDE * SIDE ||
            !isl_surf_init_s(&dev,&s,&(struct isl_surf_init_info){
                .dim=ISL_SURF_DIM_2D, .format=ISL_FORMAT_R8_UINT, .width=SIDE, .height=SIDE,
                .depth=1, .levels=1, .array_len=1, .samples=1,
                .usage=ISL_SURF_USAGE_STENCIL_BIT, .tiling_flags=ISL_TILING_4_BIT}) ||
            s.tiling != ISL_TILING_4 || s.row_pitch_B != SIDE || s.size_B != SIDE * SIDE ||
            (BASE + Z_OFFSET) % s.alignment_B ||
            dev.ds.size != 4 * (GFX125_3DSTATE_DEPTH_BUFFER_length + GFX125_3DSTATE_STENCIL_BUFFER_length +
                GFX125_3DSTATE_HIER_DEPTH_BUFFER_length + GFX125_3DSTATE_CLEAR_PARAMS_length)) return 0;
        struct isl_view view = {.format=s.format,.usage=ISL_SURF_USAGE_STENCIL_BIT,.levels=1,.array_len=1};
        memset(mem + Z_OFFSET,0,SIDE*SIDE);
        isl_emit_depth_stencil_hiz(&dev,dw,.stencil_surf=&s,.view=&view,
            .stencil_address=BASE+Z_OFFSET,.mocs=mocs);
        dw += dev.ds.size/4;
    } else if (mrt) {
        struct isl_surf z;
        if (!isl_surf_init_s(&dev, &z, &(struct isl_surf_init_info){.dim = ISL_SURF_DIM_2D, .format = ISL_FORMAT_R32_FLOAT,
                .width = SIDE, .height = SIDE, .depth = 1, .levels = 1, .array_len = 1,
                .samples = 1, .usage = ISL_SURF_USAGE_DEPTH_BIT, .tiling_flags = ISL_TILING_4_BIT}) ||
            z.tiling != ISL_TILING_4 || z.row_pitch_B != SIDE * 4 || z.size_B != RT_BYTES ||
            (BASE + Z_OFFSET) % z.alignment_B ||
            dev.ds.size != 4 * (GFX125_3DSTATE_DEPTH_BUFFER_length + GFX125_3DSTATE_STENCIL_BUFFER_length +
                GFX125_3DSTATE_HIER_DEPTH_BUFFER_length + GFX125_3DSTATE_CLEAR_PARAMS_length)) return 0;
        // Without HiZ, CLEAR_PARAMS carries no fast clear. Initialize every D32 texel.
        float *depth = (float *)(mem + Z_OFFSET);
        for (unsigned j = 0; j < SIDE * SIDE; j++) depth[j] = 1.0f;
        struct isl_view view = {.format = z.format, .usage = ISL_SURF_USAGE_DEPTH_BIT,
                                .levels = 1, .array_len = 1};
        isl_emit_depth_stencil_hiz(&dev, dw, .depth_surf = &z, .view = &view,
            .depth_address = BASE + Z_OFFSET, .mocs = mocs, .depth_clear_value = 1.0f);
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
    EMIT(3DSTATE_VF_TOPOLOGY, .PrimitiveTopologyType = quad ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST);
    if (fetch) {
        bool axial = (kind == QC_AXIAL || kind == QC_EDR);
        bool fx = kind == QC_FX || axial;
        unsigned elements = axial ? 3 : 2;
        GFX125_3DSTATE_VERTEX_BUFFERS_pack(NULL,dw++,&(struct GFX125_3DSTATE_VERTEX_BUFFERS){
            GFX125_3DSTATE_VERTEX_BUFFERS_header });
        GFX125_VERTEX_BUFFER_STATE_pack(NULL,dw,&(struct GFX125_VERTEX_BUFFER_STATE){
            .BufferPitch = 32, .AddressModifyEnable = true, .MOCS = mocs,
            .BufferStartingAddress = NM_BUFFER_VA(0), .BufferSize = 32 * (fx ? 4 : 3),
        });
        dw += GFX125_VERTEX_BUFFER_STATE_length;
        struct GFX125_3DSTATE_VERTEX_ELEMENTS ve = { GFX125_3DSTATE_VERTEX_ELEMENTS_header };
        ve.DWordLength = 1 + elements * GFX125_VERTEX_ELEMENT_STATE_length - GFX125_3DSTATE_VERTEX_ELEMENTS_length_bias;
        GFX125_3DSTATE_VERTEX_ELEMENTS_pack(NULL,dw++,&ve);
        for (unsigned i=0; i<elements; i++) {
            bool wide = fx ? i != 1 : i;
            GFX125_VERTEX_ELEMENT_STATE_pack(NULL,dw,&(struct GFX125_VERTEX_ELEMENT_STATE){
                .Valid = true, .SourceElementOffset = i == 2 ? 24 : 16*i,
                .SourceElementFormat = i == 2 ? ISL_FORMAT_R16G16B16A16_FLOAT : wide ? ISL_FORMAT_R32G32B32A32_FLOAT : ISL_FORMAT_R32G32_FLOAT,
                .Component0Control = VFCOMP_STORE_SRC, .Component1Control = VFCOMP_STORE_SRC,
                .Component2Control = wide ? VFCOMP_STORE_SRC : VFCOMP_STORE_0,
                .Component3Control = wide ? VFCOMP_STORE_SRC : VFCOMP_STORE_1_FP,
            });
            dw += GFX125_VERTEX_ELEMENT_STATE_length;
        }
        EMIT(3DSTATE_VF_INSTANCING, .VertexElementIndex = 0);
        EMIT(3DSTATE_VF_INSTANCING, .VertexElementIndex = 1);
        if (axial) EMIT(3DSTATE_VF_INSTANCING, .VertexElementIndex = 2);
        EMIT(3DSTATE_VF_SGVS);
        if (!fx) {
            enum { SCISSOR = 768 };
            GFX125_SCISSOR_RECT_pack(NULL,state+SCISSOR,&(struct GFX125_SCISSOR_RECT){
                .ScissorRectangleXMin = 37, .ScissorRectangleYMin = 29,
                .ScissorRectangleXMax = 212, .ScissorRectangleYMax = 196,
            });
            EMIT(3DSTATE_SCISSOR_STATE_POINTERS, .ScissorRectPointer = SCISSOR);
        }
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
             .InstanceIDEnable = mrt, .InstanceIDComponentNumber = mrt ? COMP_3 : 0);
    }
    EMIT(3DSTATE_VF_SGVS_2);
    // Shader addresses are relative to the instruction base, tables to STATE.
    for (unsigned layer=0; layer < (upper ? 2u : 1u); layer++) {
        if (layer) {
            EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
                 .TileCacheFlushEnable = true);
            EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .TextureCacheInvalidationEnable = true);
            EMIT(3DSTATE_BINDING_TABLE_POINTERS_PS, .PointertoPSBindingTable = UPPER_TABLE);
            p = upper;
        }
        EMIT(3DSTATE_VS, .KernelStartPointer = layer ? UPPER_VS - VS_OFFSET : 0, .Enable = true, .SIMD8DispatchEnable = true,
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
        EMIT(3DSTATE_RASTER, .CullMode = CULLMODE_NONE, .APIMode = DX101, .DXMultisampleRasterizationEnable = ms,
             .ForceMultisampling = false, .ScissorRectangleEnable = kind == VBUF,
             .ViewportZNearClipTestEnable = true, .ViewportZFarClipTestEnable = true);
        EMIT(3DSTATE_SBE, .NumberofSFOutputAttributes = p->fs.num_varying_inputs,
             .AttributeActiveComponentFormat = {ACTIVE_COMPONENT_XYZW, ACTIVE_COMPONENT_XYZW},
             .ForceVertexURBEntryReadLength = true, .VertexURBEntryReadLength = 1,
             .ForceVertexURBEntryReadOffset = true, .VertexURBEntryReadOffset = 1, .ConstantInterpolationEnable = p->fs.flat_inputs);
        EMIT(3DSTATE_WM, .BarycentricInterpolationMode = p->fs.barycentric_interp_modes,
             .ForceThreadDispatchEnable = ForceON);
        EMIT(3DSTATE_PS, .KernelStartPointer0 = (layer ? UPPER_FS : FS_OFFSET) - VS_OFFSET + p->fs.prog_offset_16,
             ._16PixelDispatchEnable = true, .BindingTableEntryCount = 1 + p->sampled + mrt + glass + dual + (kind==CUBE),
             .SamplerCount = p->sampled ? 1 : 0,
             .VectorMaskEnable = p->fs.uses_vmask, .MaximumNumberofThreadsPerPSD = p->ps_threads - 1,
             .DispatchGRFStartRegisterForConstantSetupData0 = p->fs.dispatch_grf_start_reg_16);
        EMIT(3DSTATE_PS_EXTRA, .PixelShaderValid = true, .AttributeEnable = p->fs.num_varying_inputs != 0,
             .PixelShaderUsesSourceDepth = p->fs.uses_src_depth,
             .PixelShaderUsesSourceW = p->fs.uses_src_w,
             .PixelShaderRequiresSourceDepthandorWPlaneCoefficients = p->fs.uses_depth_w_coefficients,
             .PixelShaderKillsPixel = p->fs.uses_kill);
        EMIT(3DSTATE_PS_BLEND, .HasWriteableRT = true, .ColorBufferBlendEnable = p->sampled && !blur && !resolve && !glass && !dual && RT_BPP == 4,
             .SourceBlendFactor = BLENDFACTOR_SRC_ALPHA,
             .DestinationBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
             .SourceAlphaBlendFactor = BLENDFACTOR_SRC_ALPHA,
             .DestinationAlphaBlendFactor = BLENDFACTOR_INV_SRC_ALPHA);
        if (mrt) {
            const uint16_t near_ids[] = {0,1,2,2,1,3};
            const uint32_t far_ids[] = {4,5,6,6,5,7};
            memcpy(mem + INDEX_OFFSET, near_ids, sizeof(near_ids));
            memcpy(mem + INDEX_OFFSET + 64, far_ids, sizeof(far_ids));
            for (unsigned far = 0; far < 2; far++) {
                EMIT(3DSTATE_INDEX_BUFFER, .MOCS = mocs, .IndexFormat = far ? INDEX_DWORD : INDEX_WORD,
                     .BufferStartingAddress = BASE + INDEX_OFFSET + 64 * far,
                     .BufferSize = far ? sizeof(far_ids) : sizeof(near_ids));
                EMIT(3DPRIMITIVE, .PrimitiveTopologyType = _3DPRIM_TRILIST, .VertexAccessType = RANDOM,
                     .EndOffsetEnable = false, .VertexCountPerInstance = 6, .InstanceCount = 2);
            }
        } else if (stencil) {
            enum { MASK_BLEND = 832 };
            GFX125_BLEND_STATE_ENTRY_pack(NULL,state+MASK_BLEND+4*GFX125_BLEND_STATE_length,
                &(struct GFX125_BLEND_STATE_ENTRY){.WriteDisableBlue=true,.WriteDisableRed=true,
                    .WriteDisableGreen=true,.WriteDisableAlpha=true});
            for (unsigned pass=0; pass<2; pass++) {
                if (pass) EMIT(PIPE_CONTROL,.CommandStreamerStallEnable=true,.DepthCacheFlushEnable=true,
                               .RenderTargetCacheFlushEnable=true,.TileCacheFlushEnable=true);
                EMIT(3DSTATE_BLEND_STATE_POINTERS,.BlendStatePointerValid=true,
                     .BlendStatePointer=pass ? BLEND : MASK_BLEND);
                EMIT(3DSTATE_PS_BLEND,.HasWriteableRT=pass != 0);
                EMIT(3DSTATE_WM_DEPTH_STENCIL,.StencilTestEnable=true,.StencilBufferWriteEnable=!pass,
                     .StencilTestFunction=pass ? COMPAREFUNCTION_EQUAL : COMPAREFUNCTION_ALWAYS,
                     .StencilPassDepthPassOp=pass ? STENCILOP_KEEP : STENCILOP_REPLACE,
                     .StencilReferenceValue=0x5a,.StencilTestMask=255,.StencilWriteMask=pass ? 0 : 255);
                EMIT(3DPRIMITIVE,.PrimitiveTopologyType=_3DPRIM_TRISTRIP,
                     .StartVertexLocation=4*pass,.VertexCountPerInstance=4,.InstanceCount=1);
            }
        } else if (kind==ARRAY_INDIRECT) {
            // genX_cmd_draw.c GFX7_3DPRIM_* and emit_indirect_draw_regs.
            // Metal non-indexed arguments plus an explicit zero base vertex.
            const uint32_t regs[] = {0x2434,0x2438,0x2430,0x243c,0x2440};
            const uint32_t args[] = {4,1,0,0,0};
            memcpy(mem+SYNC+64,args,sizeof(args));
            for (unsigned j=0; j<5; j++)
                load_cs_register(&dw,regs[j],BASE+SYNC+64+j*4);
            EMIT(3DPRIMITIVE,.PrimitiveTopologyType=_3DPRIM_TRISTRIP,.IndirectParameterEnable=true);
        } else EMIT(3DPRIMITIVE, .PrimitiveTopologyType = quad ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST,
             .VertexCountPerInstance = quad ? 4 : 3, .InstanceCount = 1);
    }
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
         .DepthCacheFlushEnable = mrt || stencil, .TileCacheFlushEnable = true, .DCFlushEnable = true,
         .PostSyncOperation = WriteImmediateData, .Address = BASE + SYNC + 8, .ImmediateData = POST);
#ifdef NM_OLED
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true,
         .PostSyncOperation = WriteTimestamp, .Address = BASE + SYNC + 24);
#endif
    EMIT(MI_BATCH_BUFFER_END);
    return (uint8_t *)dw - mem;
}
#undef EMIT
