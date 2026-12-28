// SPDX-License-Identifier: MIT
#pragma once
#include "surface_layout.h"
#include "../compiler/air_render.h"
#define EMIT(cmd, ...) do { \
    struct GFX125_##cmd packet = { GFX125_##cmd##_header, __VA_ARGS__ }; \
    GFX125_##cmd##_pack(NULL, dw, &packet); \
    dw += GFX125_##cmd##_length; \
} while (0)

static inline uint32_t *render_setup_at(uint32_t *dw, const nm_render_program *p, bool upper, uint64_t base, unsigned dynamic_pages) {
    const unsigned mocs = 2;
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .RenderTargetCacheFlushEnable = true,
         .DepthCacheFlushEnable = true, .DCFlushEnable = true);
    EMIT(PIPELINE_SELECT, .PipelineSelection = _3D, .MaskBits = 3);
#ifdef NM_OLED
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true,
         .PostSyncOperation = WriteTimestamp, .Address = base + SYNC + 16);
#endif
    EMIT(STATE_BASE_ADDRESS,
         .GeneralStateBaseAddressModifyEnable = true, .GeneralStateMOCS = mocs,
         .StatelessDataPortAccessMOCS = 10, .L1CacheControl = L1CC_WB,
         .SurfaceStateBaseAddressModifyEnable = true, .SurfaceStateMOCS = mocs,
         .SurfaceStateBaseAddress = base + STATE,
         .DynamicStateBaseAddressModifyEnable = true, .DynamicStateMOCS = mocs,
         .DynamicStateBaseAddress = base + STATE,
         .IndirectObjectBaseAddressModifyEnable = true, .IndirectObjectMOCS = mocs,
         .InstructionBaseAddressModifyEnable = true, .InstructionMOCS = mocs,
         .InstructionBaseAddress = base + VS_OFFSET,
         .GeneralStateBufferSizeModifyEnable = true, .GeneralStateBufferSize = 0xfffff,
         .DynamicStateBufferSizeModifyEnable = true, .DynamicStateBufferSize = dynamic_pages,
         .IndirectObjectBufferSizeModifyEnable = true, .IndirectObjectBufferSize = 1,
         .InstructionBuffersizeModifyEnable = true, .InstructionBufferSize = upper ? (UPPER_FS + 4096 - VS_OFFSET)/4096 : (STATE - VS_OFFSET)/4096,
         .BindlessSurfaceStateMOCS = mocs, .BindlessSamplerStateMOCS = mocs);
    EMIT(PIPE_CONTROL, .CommandStreamerStallEnable = true, .StateCacheInvalidationEnable = true,
         .InstructionCacheInvalidateEnable = true, .TextureCacheInvalidationEnable = true);
    EMIT(3DSTATE_BINDING_TABLE_POOL_ALLOC, .MOCS = mocs,
         .BindingTablePoolBaseAddress = base + STATE, .BindingTablePoolBufferSize = 1);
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
    return dw;
}

static inline uint32_t *render_setup(uint32_t *dw, const nm_render_program *p, bool upper) {
    return render_setup_at(dw,p,upper,BASE,1);
}
