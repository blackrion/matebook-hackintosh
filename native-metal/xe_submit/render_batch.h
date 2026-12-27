// SPDX-License-Identifier: MIT
#pragma once
#include "intel/isl/isl.h"
#include "xe_live.h"

#include "surface_layout.h"

#define EMIT(cmd, ...) do { \
    struct GFX125_##cmd packet = { GFX125_##cmd##_header, __VA_ARGS__ }; \
    GFX125_##cmd##_pack(NULL, dw, &packet); \
    dw += GFX125_##cmd##_length; \
} while (0)

static bool surface(struct isl_device *dev, uint8_t *state, unsigned offset,
                    enum isl_format format, bool tiled, bool source, unsigned mocs) {
    unsigned side = source ? TEX_SIDE : SIDE;
    unsigned address = offset == UPPER_SOURCE ? UPPER_TEX : source ? TEX : RT;
    isl_surf_usage_flags_t usage = source ? ISL_SURF_USAGE_TEXTURE_BIT :
                                            ISL_SURF_USAGE_RENDER_TARGET_BIT;
    struct isl_surf surf;
    struct isl_surf_init_info info = {.dim = ISL_SURF_DIM_2D, .format = format,
        .width = side, .height = side, .depth = 1, .levels = 1, .array_len = 1,
        .samples = 1, .usage = usage, .row_pitch_B = side * 4,
        .tiling_flags = tiled ? ISL_TILING_4_BIT : ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(dev, &surf, &info))
        return false;
    printf("ISL format=%u tiling=%u pitch=%u size=%llu alignment=%u\n",
           format, surf.tiling, surf.row_pitch_B, (unsigned long long)surf.size_B, surf.alignment_B);
    if (surf.row_pitch_B != side * 4 || surf.size_B > side * side * 4 ||
        (BASE + address) % surf.alignment_B ||
        surf.tiling != (tiled ? ISL_TILING_4 : ISL_TILING_LINEAR)) return false;
    struct isl_view view = {.usage = usage, .format = format, .levels = 1,
                            .array_len = 1, .swizzle = ISL_SWIZZLE_IDENTITY};
    isl_surf_fill_state(dev, state + offset, .surf = &surf, .view = &view,
                        .address = BASE + address, .mocs = mocs);
    return true;
}

static size_t build_batch(uint8_t *mem, const nm_render_program *p, bool tiled, bool quad, bool integer, const nm_render_program *upper) {
    uint32_t *dw = (uint32_t *)(mem + BATCH);
    uint8_t *state = mem + STATE;
    const unsigned mocs = 2; // MTL internal WB
    struct isl_device dev = {0};
    isl_device_init(&dev, p->dev);
    *(uint32_t *)(state + TABLE) = SURFACE;
    if (!surface(&dev, state, SURFACE, tiled ? ISL_FORMAT_R10G10B10A2_UNORM :
                 ISL_FORMAT_B8G8R8A8_UNORM, tiled, false, mocs)) return 0;
    if (upper) {
        uint32_t *table = (uint32_t *)(state + UPPER_TABLE);
        table[0] = SURFACE;
        table[1] = UPPER_SOURCE;
        if (!surface(&dev,state,UPPER_SOURCE,ISL_FORMAT_R8G8B8A8_UNORM,false,true,mocs)) return 0;
    }
    if (p->sampled) {
        *(uint32_t *)(state + TABLE + 4) = SOURCE;
        if (!surface(&dev, state, SOURCE, integer ? ISL_FORMAT_R8G8B8A8_UINT : ISL_FORMAT_R8G8B8A8_UNORM, false, true, mocs))
            return 0;
        GFX125_SAMPLER_STATE_pack(NULL, state + SAMPLER, &(struct GFX125_SAMPLER_STATE){
            .MinModeFilter = MAPFILTER_NEAREST, .MagModeFilter = MAPFILTER_NEAREST,
            .TCXAddressControlMode = TCM_CLAMP, .TCYAddressControlMode = TCM_CLAMP,
            .TCZAddressControlMode = TCM_CLAMP,
        });
        GFX125_BLEND_STATE_ENTRY_pack(NULL, state + BLEND + 4 * GFX125_BLEND_STATE_length,
            &(struct GFX125_BLEND_STATE_ENTRY){
                .ColorBufferBlendEnable = true, .ColorClampRange = COLORCLAMP_RTFORMAT,
                .PreBlendColorClampEnable = true, .PostBlendColorClampEnable = true,
                .SourceBlendFactor = BLENDFACTOR_SRC_ALPHA,
                .DestinationBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
                .SourceAlphaBlendFactor = BLENDFACTOR_SRC_ALPHA,
                .DestinationAlphaBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
            });
    }
    GFX125_SF_CLIP_VIEWPORT_pack(NULL, state + VIEW, &(struct GFX125_SF_CLIP_VIEWPORT){
        .ViewportMatrixElementm00 = 128, .ViewportMatrixElementm11 = -128,
        .ViewportMatrixElementm22 = 1, .ViewportMatrixElementm30 = 128,
        .ViewportMatrixElementm31 = 128, .XMaxViewPort = 255, .YMaxViewPort = 255,
        .XMinClipGuardband = -1, .YMinClipGuardband = -1,
        .XMaxClipGuardband = 1, .YMaxClipGuardband = 1,
    });
    GFX125_CC_VIEWPORT_pack(NULL, state + CC, &(struct GFX125_CC_VIEWPORT){.MaximumDepth = 1});

    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
         .DepthCacheFlushEnable = true, .DCFlushEnable = true);
    EMIT(PIPELINE_SELECT, .PipelineSelection = _3D, .MaskBits = 3);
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
         .InstructionBuffersizeModifyEnable = true, .InstructionBufferSize = upper ? (UPPER_FS + 4096 - VS_OFFSET)/4096 : 2,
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
         .ClippedDrawingRectangleYMax = SIDE - 1);
    EMIT(3DSTATE_SAMPLE_PATTERN, ._1xSample0XOffset = 0.5f, ._1xSample0YOffset = 0.5f);
    EMIT(3DSTATE_MULTISAMPLE);
    EMIT(3DSTATE_SAMPLE_MASK, .SampleMask = 1);
    EMIT(3DSTATE_DEPTH_BUFFER, .SurfaceType = SURFTYPE_NULL, .SurfaceFormat = D32_FLOAT,
         .TiledMode = TILE4, .MOCS = mocs);
    EMIT(3DSTATE_STENCIL_BUFFER, .MOCS = mocs);
    EMIT(3DSTATE_HIER_DEPTH_BUFFER, .MOCS = mocs);
    EMIT(3DSTATE_WM_DEPTH_STENCIL);
    EMIT(3DSTATE_WM_HZ_OP);
    EMIT(3DSTATE_VF);
    EMIT(3DSTATE_VF_TOPOLOGY, .PrimitiveTopologyType = quad ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST);
    GFX125_3DSTATE_VERTEX_ELEMENTS_pack(NULL, dw++, &(struct GFX125_3DSTATE_VERTEX_ELEMENTS){
        GFX125_3DSTATE_VERTEX_ELEMENTS_header });
    GFX125_VERTEX_ELEMENT_STATE_pack(NULL, dw, &(struct GFX125_VERTEX_ELEMENT_STATE){
        .Valid = true, .SourceElementFormat = ISL_FORMAT_R32G32_UINT,
        .Component0Control = VFCOMP_STORE_0, .Component1Control = VFCOMP_STORE_0,
        .Component2Control = VFCOMP_STORE_0, .Component3Control = VFCOMP_STORE_0,
    });
    dw += GFX125_VERTEX_ELEMENT_STATE_length;
    EMIT(3DSTATE_VF_INSTANCING);
    EMIT(3DSTATE_VF_SGVS, .VertexIDEnable = true, .VertexIDComponentNumber = COMP_2);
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
        EMIT(3DSTATE_RASTER, .CullMode = CULLMODE_NONE, .APIMode = DX101,
             .ViewportZNearClipTestEnable = true, .ViewportZFarClipTestEnable = true);
        EMIT(3DSTATE_SBE, .NumberofSFOutputAttributes = p->fs.num_varying_inputs,
             .AttributeActiveComponentFormat = {ACTIVE_COMPONENT_XYZW, ACTIVE_COMPONENT_XYZW},
             .ForceVertexURBEntryReadLength = true, .VertexURBEntryReadLength = 1,
             .ForceVertexURBEntryReadOffset = true, .VertexURBEntryReadOffset = 1, .ConstantInterpolationEnable = p->fs.flat_inputs);
        EMIT(3DSTATE_WM, .BarycentricInterpolationMode = p->fs.barycentric_interp_modes,
             .ForceThreadDispatchEnable = ForceON);
        EMIT(3DSTATE_PS, .KernelStartPointer0 = (layer ? UPPER_FS : FS_OFFSET) - VS_OFFSET + p->fs.prog_offset_16,
             ._16PixelDispatchEnable = true, .BindingTableEntryCount = 1 + p->sampled,
             .SamplerCount = p->sampled ? 1 : 0,
             .VectorMaskEnable = p->fs.uses_vmask, .MaximumNumberofThreadsPerPSD = p->ps_threads - 1,
             .DispatchGRFStartRegisterForConstantSetupData0 = p->fs.dispatch_grf_start_reg_16);
        EMIT(3DSTATE_PS_EXTRA, .PixelShaderValid = true, .AttributeEnable = p->fs.num_varying_inputs != 0,
             .PixelShaderUsesSourceDepth = p->fs.uses_src_depth,
             .PixelShaderUsesSourceW = p->fs.uses_src_w,
             .PixelShaderRequiresSourceDepthandorWPlaneCoefficients = p->fs.uses_depth_w_coefficients,
             .PixelShaderKillsPixel = p->fs.uses_kill);
        EMIT(3DSTATE_PS_BLEND, .HasWriteableRT = true, .ColorBufferBlendEnable = p->sampled,
             .SourceBlendFactor = BLENDFACTOR_SRC_ALPHA,
             .DestinationBlendFactor = BLENDFACTOR_INV_SRC_ALPHA,
             .SourceAlphaBlendFactor = BLENDFACTOR_SRC_ALPHA,
             .DestinationAlphaBlendFactor = BLENDFACTOR_INV_SRC_ALPHA);
        EMIT(3DPRIMITIVE, .PrimitiveTopologyType = quad ? _3DPRIM_TRISTRIP : _3DPRIM_TRILIST,
             .VertexCountPerInstance = quad ? 4 : 3, .InstanceCount = 1);
    }
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
         .TileCacheFlushEnable = true, .DCFlushEnable = true,
         .PostSyncOperation = WriteImmediateData, .Address = BASE + SYNC + 8, .ImmediateData = POST);
    EMIT(MI_BATCH_BUFFER_END);
    return (uint8_t *)dw - mem;
}
#undef EMIT
