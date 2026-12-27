// SPDX-License-Identifier: MIT
// Reuse render_batch.h state setup. Replace its example draw tail with
// caller-supplied index ranges, instance counts and inclusive HW scissor.
static size_t encodeDraw(uint8_t *mem, const nm_render_program *p, bool tiled, const XeDraw *d) {
    if (d->stencil) {
        size_t size = build_batch(mem,p,false,STENCIL,NULL,NULL);
        // Repack the two fixed-function packets at their known tail positions.
        unsigned passWords = GFX125_3DSTATE_BLEND_STATE_POINTERS_length + GFX125_3DSTATE_PS_BLEND_length +
            GFX125_3DSTATE_WM_DEPTH_STENCIL_length + GFX125_3DPRIMITIVE_length;
        unsigned tail = GFX125_MI_BATCH_BUFFER_END_length + GFX125_PIPE_CONTROL_length +
            GFX125_3DPRIMITIVE_length + GFX125_3DSTATE_WM_DEPTH_STENCIL_length;
        if (size > VS_OFFSET || size < 4*(tail+passWords+GFX125_PIPE_CONTROL_length)) return 0;
        for (unsigned i=0;i<2;i++) {
            uint32_t *at = (uint32_t *)(mem+size)-tail-(i ? 0 : passWords+GFX125_PIPE_CONTROL_length);
            struct GFX125_3DSTATE_WM_DEPTH_STENCIL cmd = {
                GFX125_3DSTATE_WM_DEPTH_STENCIL_header,.StencilTestEnable=true,.StencilBufferWriteEnable=!i,
                .StencilTestFunction=i ? COMPAREFUNCTION_EQUAL : COMPAREFUNCTION_ALWAYS,
                .StencilPassDepthPassOp=i ? STENCILOP_KEEP : STENCILOP_REPLACE,
                .StencilReferenceValue=d->reference[i],.StencilTestMask=255,.StencilWriteMask=i ? 0 : 255};
            uint32_t packet[GFX125_3DSTATE_WM_DEPTH_STENCIL_length];
            GFX125_3DSTATE_WM_DEPTH_STENCIL_pack(NULL,packet,&cmd);
            if (*at != packet[0]) return 0;
            memcpy(at,packet,sizeof(packet));
        }
        return size;
    }
    size_t bytes = build_batch(mem, d->producer ?: p, tiled && !d->producer, d->second ? PRIMITIVES : d->sky ? SKYLIGHT : LOCAL, NULL, NULL);
    if (!bytes || bytes + 128 > VS_OFFSET) return 0;
    unsigned tail = GFX125_PIPE_CONTROL_length + GFX125_MI_BATCH_BUFFER_END_length +
                    (d->second ? 2 * (GFX125_3DSTATE_INDEX_BUFFER_length + GFX125_3DPRIMITIVE_length)
                               : GFX125_3DPRIMITIVE_length);
    if (bytes < 4 * tail) return 0;
    uint32_t *dw = (uint32_t *)(mem + bytes) - tail;
#define PACK(cmd, ...)                                                                                       \
    do {                                                                                                     \
        GFX125_##cmd##_pack(NULL, dw, &(struct GFX125_##cmd){GFX125_##cmd##_header, __VA_ARGS__});           \
        dw += GFX125_##cmd##_length;                                                                         \
    } while (0)
    if (d->cull || d->winding || d->width != SIDE || d->height != SIDE) {
        GFX125_SCISSOR_RECT_pack(NULL, mem + STATE + 768,
                                 &(struct GFX125_SCISSOR_RECT){.ScissorRectangleXMin = d->x,
                                                               .ScissorRectangleYMin = d->y,
                                                               .ScissorRectangleXMax = d->x + d->width - 1,
                                                               .ScissorRectangleYMax = d->y + d->height - 1});
        PACK(3DSTATE_SCISSOR_STATE_POINTERS, .ScissorRectPointer = 768);
        PACK(3DSTATE_RASTER, .CullMode = d->cull==2 ? CULLMODE_BACK : d->cull ? CULLMODE_FRONT : CULLMODE_NONE,
             .FrontWinding = d->winding, .APIMode = DX101, .ScissorRectangleEnable = true,
             .ViewportZNearClipTestEnable = true, .ViewportZFarClipTestEnable = true);
    }
    for (unsigned i = 0; i < d->count; i++) {
        XeIndexed a = d->draws[i];
        unsigned offset = INDEX_OFFSET + i * 4096;
        memcpy(mem + offset, a.indices, a.count * a.width);
        PACK(3DSTATE_INDEX_BUFFER, .MOCS = 2, .IndexFormat = a.width == 2 ? INDEX_WORD : INDEX_DWORD,
             .BufferStartingAddress = BASE + offset, .BufferSize = a.count * a.width);
        PACK(3DPRIMITIVE, .PrimitiveTopologyType = _3DPRIM_TRILIST, .VertexAccessType = RANDOM,
             .VertexCountPerInstance = a.count, .InstanceCount = a.instances);
    }
    if (!d->count)
        PACK(3DPRIMITIVE, .PrimitiveTopologyType = _3DPRIM_TRILIST, .VertexCountPerInstance = 3,
             .InstanceCount = 1);
    PACK(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
         .DepthCacheFlushEnable = d->second != NULL, .TileCacheFlushEnable = true, .DCFlushEnable = true,
         .PostSyncOperation = WriteImmediateData, .Address = BASE + SYNC + 8, .ImmediateData = POST);
    if (d->producer) {
        PACK(PIPE_CONTROL, .CommandStreamerStallEnable=true, .TextureCacheInvalidationEnable=true,
             .StateCacheInvalidationEnable=true, .InstructionCacheInvalidateEnable=true);
        size_t n=xeComposite(mem+XeGraphOffset,p);
        if (!n || (uint8_t *)dw-mem+n>VS_OFFSET) return 0;
        memcpy(dw,mem+XeGraphOffset,n);
        return (uint8_t *)dw-mem+n;
    }
    PACK(MI_BATCH_BUFFER_END);
#undef PACK
    return (uint8_t *)dw - mem;
}

// MIT native-metal/xe_submit/storage_2d.h without the standalone submit harness.
static bool bind_storage_2d(uint8_t *image, bool array) {
    struct intel_device_info info = {0};
    if (!intel_get_device_info_for_build(0x7d55, &info)) return false;
    info.mem_alignment = 4096;
    struct isl_device dev = {0};
    isl_device_init(&dev, &info);
    if (array) {
        *(uint32_t *)(image+STATE+NM_CS_TABLE+4)=SURFACE;
        return array_surface(&dev,image+STATE+SURFACE,true);
    }
    struct isl_surf surf;
    struct isl_surf_init_info init = {.dim = ISL_SURF_DIM_2D,
                                      .format = ISL_FORMAT_B8G8R8A8_UNORM,
                                      .width = SIDE,
                                      .height = SIDE,
                                      .depth = 1,
                                      .levels = 1,
                                      .array_len = 1,
                                      .samples = 1,
                                      .usage = ISL_SURF_USAGE_STORAGE_BIT,
                                      .row_pitch_B = SIDE * 4,
                                      .tiling_flags = ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(&dev, &surf, &init) || surf.size_B > RT_BYTES || surf.row_pitch_B != SIDE * 4 ||
        (BASE + RT) % surf.alignment_B)
        return false;
    struct isl_view view = {.usage = ISL_SURF_USAGE_STORAGE_BIT,
                            .format = surf.format,
                            .levels = 1,
                            .array_len = 1,
                            .swizzle = ISL_SWIZZLE_IDENTITY};
    isl_surf_fill_state(&dev, image + STATE + SURFACE, .surf = &surf, .view = &view, .address = BASE + RT,
                        .mocs = 2);
    uint32_t *table = (uint32_t *)(image + STATE + NM_CS_TABLE);
    table[1] = SURFACE;
    return true;
}

// Import the allocation once. Replace both example views with the actual
// IOSurface layout before publishing the command BO to the engine.
static size_t encodeVideo(uint8_t *mem,const nm_render_program *p,bool tiled,const XeDraw *d) {
    bool ten=d->video==2;
    size_t bytes=build_batch(mem,p,tiled,ten ? YUV10 : YUV8,NULL,NULL);
    if (!bytes) return 0;
    struct isl_device dev={0};
    isl_device_init(&dev,p->dev);
    for (unsigned i=0;i<2;i++) {
        enum isl_format fmt=ten ? (i ? ISL_FORMAT_R16G16_UNORM : ISL_FORMAT_R16_UNORM)
                                : (i ? ISL_FORMAT_R8G8_UNORM : ISL_FORMAT_R8_UNORM);
        unsigned side=SIDE>>i;
        struct isl_surf surf;
        struct isl_surf_init_info init={.dim=ISL_SURF_DIM_2D,.format=fmt,.width=side,.height=side,
            .depth=1,.levels=1,.array_len=1,.samples=1,.usage=ISL_SURF_USAGE_TEXTURE_BIT,
            .row_pitch_B=d->pitch[i],.tiling_flags=ISL_TILING_LINEAR_BIT};
        uint64_t addr=BASE+RT+RT_BYTES+d->offset[i];
        if (!isl_surf_init_s(&dev,&surf,&init) || surf.row_pitch_B!=d->pitch[i] ||
            surf.size_B>side*d->pitch[i] || d->offset[i]+surf.size_B>d->videoBytes ||
            addr%surf.alignment_B) return 0;
        struct isl_view view={.usage=ISL_SURF_USAGE_TEXTURE_BIT,.format=fmt,.levels=1,
            .array_len=1,.swizzle=ISL_SWIZZLE_IDENTITY};
        isl_surf_fill_state(&dev,mem+STATE+(i ? UPPER_SOURCE : SOURCE),
                            .surf=&surf,.view=&view,.address=addr,.mocs=2);
    }
    return bytes;
}
