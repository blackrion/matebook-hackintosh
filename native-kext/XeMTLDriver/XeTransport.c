// SPDX-License-Identifier: MIT
#include "XeTransport.h"
#include "xe_submit/render_batch.h"
#include <pthread.h>

// xe_live.h has one translation-unit-local port. Serialize its entire lifetime.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static bool connectGPU(void) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXe"));
    if (!s) return false;
    kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0, &g_conn);
    IOObjectRelease(s);
    if (kr) return false;
    uint64_t pci[8];
    uint32_t count = 8;
    if (!IOConnectCallScalarMethod(g_conn, 1, NULL, 0, pci, &count) &&
        count >= 3 && pci[0] == 0x8086 && pci[1] == 0x7d55) return true;
    IOServiceClose(g_conn);
    return false;
}

static bool available(void) {
    if (!audit_passed(audit_loaded_images())) return false;
    pthread_mutex_lock(&lock);
    bool ok = connectGPU();
    if (ok) IOServiceClose(g_conn);
    pthread_mutex_unlock(&lock);
    return ok;
}

// MIT walker from native-metal/xe_submit/vec_add_live.c (22bda88).
static size_t emit_compute_batch(uint32_t *dw,
                                 const nm_intel_cs_binary_t *bin,
                                 uint64_t isa_va,
                                 uint64_t a_va,
                                 uint64_t b_va,
                                 uint64_t c_va,
                                 uint64_t postsync_va,
                                 uint32_t num_groups_x) {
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
            .L1CacheControl = L1CC_UC,
            .SurfaceStateBaseAddressModifyEnable = true,
            .SurfaceStateMOCS = mocs_internal,
            .SurfaceStateBaseAddress = 0,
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
            .InstructionBufferSize = 1,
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
                .ThreadGroupIDYDimension = 1,
                .ThreadGroupIDZDimension = 1,
                .ThreadGroupIDStartingX = 0,
                .ThreadGroupIDStartingY = 0,
                .ThreadGroupIDStartingZ = 0,
                .InterfaceDescriptor = {
                    .KernelStartPointer = bin->prog_offset,
                    .FloatingPointMode = IEEE754,
                    .DenormMode = Ftz,
                    .SamplerCount = Nosamplersused,
                    .BindingTableEntryCount = 0,
                    .NumberofThreadsinGPGPUThreadGroup = bin->threads_per_tg,
                    .SharedLocalMemorySize = Encodes0K,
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
    *dw++ = (0x0au << 23);
    return (size_t)(dw - start) * sizeof(uint32_t);
}

static uint64_t address(unsigned i) { return BASE + RT + (i << 24); }

static bool submit(const nm_intel_cs_binary_t *cs, const XeBinding *bindings, unsigned groups,
                   const nm_render_program *render, bool tiled, const void *texture,
                   const void *vertex, const void *clip) {
    bool ok = false, mapped = false;
    unsigned imported = 0, count = cs ? 3 : 1;
    uint32_t bo = 0;
    uint8_t *mem = NULL;
    struct drm_xe_vm_create vm = {0};
    struct drm_xe_engine_class_instance engine = {
        .engine_class = cs ? DRM_XE_ENGINE_CLASS_COMPUTE : DRM_XE_ENGINE_CLASS_RENDER
    };
    struct drm_xe_exec_queue_create q = {
        .width = 1, .num_placements = 1, .instances = (uintptr_t)&engine
    };
    pthread_mutex_lock(&lock);
    if (!connectGPU()) goto unlock;
    if (xe_ioctl(DRM_IOCTL_XE_VM_CREATE, &vm)) goto done;
    q.vm_id = vm.vm_id;
    bo = xe_bo_create(RT);
    if (!bo || !(mem = xe_bo_map(bo, RT)) ||
        xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_MAP, bo, BASE, RT)) goto done;
    mapped = true;
    memset(mem, 0, RT);
    size_t bytes;
    if (cs) {
        memcpy(mem + VS_OFFSET, cs->binary, cs->binary_size);
        bytes = emit_compute_batch((uint32_t *)mem, cs, BASE + VS_OFFSET,
            address(0) + bindings[0].offset, address(1) + bindings[1].offset,
            address(2) + bindings[2].offset, BASE + SYNC + 8, groups);
    } else {
        memcpy(mem + VS_OFFSET, render->vs_code, render->vs.base.base.program_size);
        memcpy(mem + FS_OFFSET, render->fs_code, render->fs.base.program_size);
        if (texture) memcpy(mem+TEX,texture,TEX_SIDE*TEX_SIDE*4);
        if (vertex) memcpy(mem+NM_BUFFER_VA(0)-BASE,vertex,32);
        if (clip) memcpy(mem+NM_BUFFER_VA(1)-BASE,clip,16);
        bytes = build_batch(mem, render, tiled, false, false, NULL);
    }
    if (!bytes || bytes > VS_OFFSET) goto done;
    cpu_clflush_range(mem, RT);
    for (; imported < count; imported++) {
        XeBinding r = bindings[imported];
        if (!r.pages || ((uintptr_t)r.pages & 4095) || !r.length ||
            (r.length & 4095) || r.length > (1u << 24)) goto done;
        struct drm_xe_vm_bind b = {.vm_id = vm.vm_id, .num_binds = 1};
        b.bind.op = DRM_XE_VM_BIND_OP_MAP_USERPTR;
        b.bind.userptr = (uintptr_t)r.pages;
        b.bind.addr = address(imported);
        b.bind.range = r.length;
        b.bind.pat_index = 3;
        cpu_clflush_range(r.pages, r.length);
        if (xe_ioctl(DRM_IOCTL_XE_VM_BIND, &b)) goto done;
    }
    if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q)) goto done;
    volatile uint64_t *sync = (volatile uint64_t *)(mem + SYNC);
    struct drm_xe_sync uf = {
        .type = DRM_XE_SYNC_TYPE_USER_FENCE, .flags = DRM_XE_SYNC_FLAG_SIGNAL,
        .addr = BASE + SYNC, .timeline_value = 0x55aa0002
    };
    struct drm_xe_exec ex = {
        .exec_queue_id = q.exec_queue_id, .num_syncs = 1, .syncs = (uintptr_t)&uf,
        .address = BASE + BATCH, .num_batch_buffer = 1
    };
    struct drm_xe_wait_user_fence wait = {
        .addr = (uintptr_t)sync, .op = DRM_XE_UFENCE_WAIT_OP_EQ,
        .value = uf.timeline_value, .mask = ~0ull, .timeout = 2000000000ll,
        .exec_queue_id = q.exec_queue_id
    };
    if (xe_ioctl(DRM_IOCTL_XE_EXEC, &ex) || xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE, &wait)) goto done;
    cpu_clflush_range(sync, 64);
    printf("8086:7D55 %s PAT3 user_fence=%llx postsync=%llx\n", cs ? "CCS0" : "RCS0", sync[0], sync[1]);
    ok = sync[0] == uf.timeline_value && sync[1] == POST;
    cpu_clflush_range(bindings[count-1].pages, bindings[count-1].length);
done:
    if (q.exec_queue_id) {
        struct drm_xe_exec_queue_destroy d = {.exec_queue_id = q.exec_queue_id};
        if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &d)) ok = false;
    }
    while (imported) {
        --imported;
        if (xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0,
                          address(imported), bindings[imported].length)) ok = false;
    }
    if (mapped && xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, BASE, RT)) ok = false;
    xe_bo_unmap(bo, mem);
    xe_bo_close(bo);
    if (vm.vm_id) {
        struct drm_xe_vm_destroy d = {.vm_id = vm.vm_id};
        if (xe_ioctl(DRM_IOCTL_XE_VM_DESTROY, &d)) ok = false;
    }
    IOServiceClose(g_conn);
unlock:
    pthread_mutex_unlock(&lock);
    return ok;
}

static bool compute(const nm_intel_cs_binary_t *c, const XeBinding b[3], unsigned groups) {
    if (!groups || groups > 65536 || !c->binary_size || c->binary_size > 4096 ||
        c->prog_offset >= c->binary_size || !c->uses_inline_data || c->num_buffers != 3 ||
        c->push_size || c->local_size[0] != 64 || c->local_size[1] != 1 || c->local_size[2] != 1)
        return false;
    return submit(c, b, groups, NULL, false, NULL, NULL, NULL);
}

static bool render(const nm_render_program *p, void *pixels, bool tiled,
                   const void *texture, const void *vertex, const void *clip) {
    if (!p->vs.uses_vertexid || !p->vs.base.urb_read_length || p->sampled != !!texture ||
        (texture && tiled) || (!!vertex != !!clip) ||
        !p->vs.base.base.program_size || p->vs.base.base.program_size > 4096 ||
        p->fs.base.program_size > 4096 || !p->fs.dispatch_16 ||
        p->fs.prog_offset_16 >= p->fs.base.program_size || p->fs.prog_offset_16 % 64 ||
        p->fs.num_varying_inputs != (texture ? 2 : 0) || p->vs.base.base.total_scratch || p->fs.base.total_scratch)
        return false;
    XeBinding target = {pixels, RT_BYTES, 0};
    return submit(NULL, &target, 0, p, tiled, texture, vertex, clip);
}

static bool offline(void) { return false; }
const XeTransport XeOffline = {.available = offline};
const XeTransport XePrototype = {.available = available, .compute = compute, .render = render};

static bool standardAvailable(void) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("XeGraphics"));
    if (!service) return false;
    bool ok = IOObjectConformsTo(service, "IOAccelerator");
    IOObjectRelease(service);
    return ok;
}

// Packet transport only. No speculative translation of Metal shaders
// to undocumented IOAccelNewResourceArgs or CommandQueueSubmitArgs.
const XeTransport XeIOAccelerator = {
    .available = standardAvailable, .handshake = xeHandshake, .exchange = xeExchange
};
