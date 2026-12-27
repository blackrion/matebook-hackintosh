// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/air_to_intel.h"
#include "xe_live.h"

enum { NM_CS_TABLE = 64 };

static size_t emit_compute_batch(uint32_t *dw,
                                 const nm_intel_cs_binary_t *bin,
                                 uint64_t isa_va,
                                 uint64_t a_va,
                                 uint64_t b_va,
                                 uint64_t c_va,
                                 uint64_t postsync_va,
                                 uint32_t num_groups_x,
                                 uint32_t num_groups_y,
                                 uint64_t state_va) {
    // Only the 1 KiB SLM allocation has been validated for this walker.
    if (bin->shared_bytes > 1024) return 0;
    uint32_t *start = dw;

    // 1. PIPELINE_SELECT -> GPGPU
    {
        struct GFX125_PIPELINE_SELECT ps = {
            GFX125_PIPELINE_SELECT_header,
            .PipelineSelection = GPGPU,
            .MaskBits = 0x3,
        };
        GFX125_PIPELINE_SELECT_pack(NULL, dw, &ps);
        dw += GFX125_PIPELINE_SELECT_length;
    }

    // 2. STATE_BASE_ADDRESS (MTL MOCS: internal = 1<<1, uncached GO:Mem = 5<<1)
    {
        const uint32_t mocs_internal = 1u << 1;
        const uint32_t mocs_uncached = 5u << 1;
        struct GFX125_STATE_BASE_ADDRESS sba = {
            GFX125_STATE_BASE_ADDRESS_header,
            .GeneralStateBaseAddressModifyEnable = true,
            .GeneralStateMOCS = mocs_internal,
            .GeneralStateBaseAddress = 0,
            .StatelessDataPortAccessMOCS = mocs_uncached,
            .L1CacheControl = L1CC_WB,
            .SurfaceStateBaseAddressModifyEnable = true,
            .SurfaceStateMOCS = mocs_internal,
            .SurfaceStateBaseAddress = state_va,
            .DynamicStateBaseAddressModifyEnable = true,
            .DynamicStateMOCS = mocs_internal,
            .DynamicStateBaseAddress = 0,
            .IndirectObjectBaseAddressModifyEnable = true,
            .IndirectObjectMOCS = mocs_internal,
            .IndirectObjectBaseAddress = 0,
            .InstructionBaseAddressModifyEnable = true,
            .InstructionMOCS = mocs_internal,
            .InstructionBaseAddress = isa_va,
            .GeneralStateBufferSizeModifyEnable = true,
            .GeneralStateBufferSize = 0xfffff,
            .DynamicStateBufferSizeModifyEnable = true,
            .DynamicStateBufferSize = 0xfffff,
            .IndirectObjectBufferSizeModifyEnable = true,
            .IndirectObjectBufferSize = 0xfffff,
            .InstructionBuffersizeModifyEnable = true,
            .InstructionBufferSize = (bin->binary_size + 4095u) / 4096u,
            .BindlessSurfaceStateBaseAddressModifyEnable = true,
            .BindlessSurfaceStateMOCS = mocs_internal,
            .BindlessSurfaceStateBaseAddress = 0,
            .BindlessSurfaceStateSize = 0,
            .BindlessSamplerStateBaseAddressModifyEnable = true,
            .BindlessSamplerStateMOCS = mocs_internal,
            .BindlessSamplerStateBaseAddress = 0,
            .BindlessSamplerStateBufferSize = 0,
        };
        GFX125_STATE_BASE_ADDRESS_pack(NULL, dw, &sba);
        dw += GFX125_STATE_BASE_ADDRESS_length;
    }

    if (state_va) {
        struct GFX125_3DSTATE_BINDING_TABLE_POOL_ALLOC pool = {
            GFX125_3DSTATE_BINDING_TABLE_POOL_ALLOC_header,
            .MOCS = 2, .BindingTablePoolBaseAddress = state_va, .BindingTablePoolBufferSize = 1,
        };
        GFX125_3DSTATE_BINDING_TABLE_POOL_ALLOC_pack(NULL,dw,&pool);
        dw += GFX125_3DSTATE_BINDING_TABLE_POOL_ALLOC_length;
    }

    // 3. CFE_STATE
    {
        struct GFX125_CFE_STATE cfe = {
            GFX125_CFE_STATE_header,
            .NumberofWalkers = 1,
            .FusedEUDispatch = false,
            .OverDispatchControl = OverDispatchNormal,
            .MaximumNumberofThreads = bin->max_cs_threads ? bin->max_cs_threads : 512,
        };
        GFX125_CFE_STATE_pack(NULL, dw, &cfe);
        dw += GFX125_CFE_STATE_length;
    }

    // 4. COMPUTE_WALKER with 24-byte inline buffer pointers + PostSync flush/write
    {
        uint32_t simd_enc = (bin->simd_size == 32) ? SIMD32 :
                            (bin->simd_size == 16) ? SIMD16 : SIMD8;
        struct GFX125_COMPUTE_WALKER cw = {
            GFX125_COMPUTE_WALKER_header,
            .body = {
                .IndirectDataLength = 0,
                .IndirectDataStartAddress = 0,
                .MessageSIMD = simd_enc,
                .TileLayout = Linear,
                .WalkOrder = bin->walk_order,
                .EmitInlineParameter = true,
                .EmitLocal = bin->generate_local_id,
                .GenerateLocalID = bin->generate_local_id != 0,
                .SIMDSize = simd_enc,
                .ExecutionMask = bin->right_mask,
                .LocalXMaximum = bin->local_size[0] - 1,
                .LocalYMaximum = bin->local_size[1] - 1,
                .LocalZMaximum = bin->local_size[2] - 1,
                .ThreadGroupIDXDimension = num_groups_x,
                .ThreadGroupIDYDimension = num_groups_y,
                .ThreadGroupIDZDimension = 1,
                .ThreadGroupIDStartingX = 0,
                .ThreadGroupIDStartingY = 0,
                .ThreadGroupIDStartingZ = 0,
                .InterfaceDescriptor = {
                    .KernelStartPointer = bin->prog_offset,
                    .FloatingPointMode = IEEE754,
                    .DenormMode = Ftz,
                    .SamplerCount = Nosamplersused,
                    .BindingTableEntryCount = state_va ? 2 : 0,
                    .BindingTablePointer = state_va ? NM_CS_TABLE : 0,
                    .NumberofThreadsinGPGPUThreadGroup = bin->threads_per_tg,
                    .SharedLocalMemorySize = bin->shared_bytes ? Encodes1K : Encodes0K,
                    .PreferredSLMAllocationSize = bin->preferred_slm,
                    .BarrierEnable = bin->uses_barrier,
                    .NumberOfBarriers = bin->uses_barrier ? BARRIER_SIZE_B1 : BARRIER_SIZE_NONE,
                },
                .PostSync = {
                    .Operation = WriteImmediateData,
                    .HDCPipelineFlush = true,
                    .L3flush = true,
                    .MOCS = 5u << 1,
                    .DestinationAddress = postsync_va,
                    .ImmediateData = 0xC0FFEE123456789Aull,
                },
                .InlineData = {
                    (uint32_t)(a_va & 0xffffffffu), (uint32_t)(a_va >> 32),
                    (uint32_t)(b_va & 0xffffffffu), (uint32_t)(b_va >> 32),
                    (uint32_t)(c_va & 0xffffffffu), (uint32_t)(c_va >> 32),
                    0u, 0u,
                },
            },
        };
        GFX125_COMPUTE_WALKER_pack(NULL, dw, &cw);
        dw += GFX125_COMPUTE_WALKER_length;
    }

    // 5. MI_BATCH_BUFFER_END
    GFX125_MI_BATCH_BUFFER_END_pack(NULL,dw,&(struct GFX125_MI_BATCH_BUFFER_END){
        GFX125_MI_BATCH_BUFFER_END_header });
    dw += GFX125_MI_BATCH_BUFFER_END_length;
    return (size_t)(dw - start) * sizeof(uint32_t);
}
