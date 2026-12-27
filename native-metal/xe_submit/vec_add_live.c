// SPDX-License-Identifier: MIT
// Stage 1.1 Milestone: Standalone native Intel Xe-LPG (8086:7D55, gfx 12.70)
// compute prototype on macOS 26.7.3 Tahoe.
//
// Pipeline:
//   real .metallib (xcrun metal)
//     -> pure-C MIT AIR Bitcode decoder (zero libLLVM)
//     -> NIR -> standalone Mesa brw_compiler (zero Vulkan / zero ANV / zero SPIR-V)
//     -> gen125 COMPUTE_WALKER batch buffer
//     -> live 8086:7D55 hardware COMPUTE queue execution
//     -> element-by-element CPU reference verification + zero-Vulkan dyld audit.

#include "../air/metallib.h"
#include "../air/air_bc.h"
#include "../compiler/air_to_intel.h"

#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <immintrin.h>
#include "../tests/image_audit.h"
#include <mach/mach_time.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "xe_drm.h"

// Provide minimal address hooks required by Mesa's generated gen125_pack.h
#define __gen_user_data void
#define __gen_address_type uint64_t
static inline uint64_t __gen_combine_address(__gen_user_data *data, void *location,
                                             __gen_address_type address, uint32_t delta) {
    (void)data; (void)location;
    return address + delta;
}
#define __gen_combine_address __gen_combine_address

#include "intel/genxml/gen125_pack.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static io_connect_t g_conn = IO_OBJECT_NULL;

static int xe_ioctl(unsigned long req, void *arg) {
    uint64_t in[2] = { req, (uint64_t)(uintptr_t)arg };
    uint64_t out = 0;
    uint32_t n = 1;
    kern_return_t kr = IOConnectCallScalarMethod(g_conn, 0, in, 2, &out, &n);
    if (kr != KERN_SUCCESS) {
        errno = EIO;
        return -1;
    }
    errno = (int)out;
    return out ? -1 : 0;
}

static uint32_t xe_bo_create(uint64_t size) {
    struct drm_xe_gem_create g;
    memset(&g, 0, sizeof(g));
    g.size = size;
    g.placement = 1; // system memory (UMA on 7D55)
    g.cpu_caching = DRM_XE_GEM_CPU_CACHING_WB;
    if (xe_ioctl(DRM_IOCTL_XE_GEM_CREATE, &g) != 0) {
        fprintf(stderr, "DRM_IOCTL_XE_GEM_CREATE(%llu) failed: errno=%d\n",
                (unsigned long long)size, errno);
        return 0;
    }
    return g.handle;
}

static void *xe_bo_map(uint32_t handle, uint64_t size) {
    struct drm_xe_gem_mmap_offset m;
    memset(&m, 0, sizeof(m));
    m.handle = handle;
    if (xe_ioctl(DRM_IOCTL_XE_GEM_MMAP_OFFSET, &m) != 0) {
        fprintf(stderr, "DRM_IOCTL_XE_GEM_MMAP_OFFSET failed: errno=%d\n", errno);
        return NULL;
    }
    mach_vm_address_t addr = 0;
    mach_vm_size_t sz = size;
    kern_return_t kr = IOConnectMapMemory64(g_conn, (uint32_t)(m.offset >> 12),
                                            mach_task_self(), &addr, &sz, kIOMapAnywhere);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "IOConnectMapMemory64 failed: kr=0x%x\n", kr);
        return NULL;
    }
    return (void *)(uintptr_t)addr;
}

static void xe_bo_unmap(uint32_t handle, void *ptr) {
    if (!ptr) return;
    struct drm_xe_gem_mmap_offset m;
    memset(&m, 0, sizeof(m));
    m.handle = handle;
    if (xe_ioctl(DRM_IOCTL_XE_GEM_MMAP_OFFSET, &m) == 0) {
        IOConnectUnmapMemory64(g_conn, (uint32_t)(m.offset >> 12),
                               mach_task_self(), (mach_vm_address_t)(uintptr_t)ptr);
    }
}

static void xe_bo_close(uint32_t handle) {
    if (!handle) return;
    struct drm_gem_close c;
    memset(&c, 0, sizeof(c));
    c.handle = handle;
    xe_ioctl(DRM_IOCTL_GEM_CLOSE, &c);
}

static int xe_vm_bind_bo(uint32_t vm_id, uint32_t op, uint32_t handle,
                         uint64_t gpu_va, uint64_t range) {
    struct drm_xe_vm_bind b;
    memset(&b, 0, sizeof(b));
    b.vm_id = vm_id;
    b.num_binds = 1;
    b.bind.obj = handle;
    b.bind.addr = gpu_va;
    b.bind.range = range;
    b.bind.op = op;
    // MTL BSpec 45101: PAT 3 = WB 1-way coherent (matches DRM_XE_GEM_CPU_CACHING_WB).
    b.bind.pat_index = 3;
    return xe_ioctl(DRM_IOCTL_XE_VM_BIND, &b);
}

static void cpu_clflush_range(const volatile void *p, size_t len) {
    const char *cp = (const char *)p;
    for (size_t o = 0; o < len; o += 64) {
        _mm_clflush(cp + o);
    }
    _mm_mfence();
}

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

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "/tmp/native-metal-proto/vec_add.metallib";
    enum { N = 4096 };
    const uint32_t LOCAL_X = 64;
    const uint32_t GROUPS_X = N / LOCAL_X;
    const uint64_t BUF_BYTES = N * sizeof(float);

    // 1. Load .metallib -> decode AIR -> compile NIR -> Intel Xe-LPG 12.70 ISA
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror("fopen"); return 1; }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *fbuf = (uint8_t *)malloc((size_t)fsz);
    if (!fbuf || fread(fbuf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp); free(fbuf); return 1;
    }
    fclose(fp);

    char err[256] = {0};
    nm_metallib_t lib;
    if (!nm_metallib_parse(fbuf, (size_t)fsz, &lib, err, sizeof(err))) {
        fprintf(stderr, "metallib parse failed: %s\n", err);
        free(fbuf); return 1;
    }
    const nm_metallib_fn_t *fn = nm_metallib_find(&lib, "vec_add");
    if (!fn) {
        fprintf(stderr, "vec_add not found\n");
        nm_metallib_dispose(&lib); free(fbuf); return 1;
    }
    nm_air_module_t mod;
    if (!nm_air_bc_decode(fn->bitcode, fn->bitcode_size, fn->name, &mod, err, sizeof(err))) {
        fprintf(stderr, "AIR decode failed: %s\n", err);
        nm_metallib_dispose(&lib); free(fbuf); return 1;
    }
    nm_intel_cs_binary_t bin;
    if (!nm_compile_air_to_intel_cs(&mod, LOCAL_X, &bin, err, sizeof(err))) {
        fprintf(stderr, "AIR->NIR->Intel Xe-LPG compile failed: %s\n", err);
        nm_air_module_dispose(&mod); nm_metallib_dispose(&lib); free(fbuf); return 1;
    }

    if (bin.binary_size > 4096 || bin.prog_offset >= bin.binary_size ||
        !bin.uses_inline_data || bin.num_buffers != 3 || bin.push_size != 0 ||
        bin.local_size[0] != LOCAL_X || bin.local_size[1] != 1 || bin.local_size[2] != 1) {
        fprintf(stderr, "compiled kernel does not fit the Stage 1.1 walker\n");
        return 1;
    }

    // 2. Open live 8086:7D55 device (prototype submission channel; Stage 1.3 converges to IOAccelerator)
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXe"));
    if (svc == IO_OBJECT_NULL) {
        fprintf(stderr, "IntelXe service not found\n");
        return 1;
    }
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &g_conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "IOServiceOpen failed: 0x%x\n", kr);
        return 1;
    }

    // Query PCI identity to confirm 8086:7D55
    uint64_t pci[8] = {0};
    uint32_t pcin = 8;
    kr = IOConnectCallScalarMethod(g_conn, 1, NULL, 0, pci, &pcin);
    if (kr != KERN_SUCCESS || pcin < 3 || pci[0] != 0x8086 || pci[1] != 0x7d55) {
        fprintf(stderr, "expected Intel Xe-LPG 8086:7d55\n");
        IOServiceClose(g_conn);
        return 1;
    }

    // 3. Create VM & allocate UMA BOs (A, B, C, ISA, Batch, Fence+PostSync)
    struct drm_xe_vm_create vmc = { .flags = 0 };
    if (xe_ioctl(DRM_IOCTL_XE_VM_CREATE, &vmc) != 0) {
        fprintf(stderr, "VM_CREATE failed: errno=%d\n", errno);
        return 1;
    }
    uint32_t vm_id = vmc.vm_id;

    enum {
        VA_ISA      = 0x00100000ull,
        VA_BATCH    = 0x00200000ull,
        VA_SYNC     = 0x00300000ull,
        VA_A        = 0x01000000ull,
        VA_B        = 0x02000000ull,
        VA_C        = 0x03000000ull,
    };

    uint32_t bo_isa   = xe_bo_create(4096);
    uint32_t bo_batch = xe_bo_create(4096);
    uint32_t bo_sync  = xe_bo_create(4096);
    uint32_t bo_a     = xe_bo_create(BUF_BYTES);
    uint32_t bo_b     = xe_bo_create(BUF_BYTES);
    uint32_t bo_c     = xe_bo_create(BUF_BYTES);

    uint8_t  *p_isa   = (uint8_t *)xe_bo_map(bo_isa, 4096);
    uint32_t *p_batch = (uint32_t *)xe_bo_map(bo_batch, 4096);
    volatile uint64_t *p_sync = (volatile uint64_t *)xe_bo_map(bo_sync, 4096);
    float *p_a = (float *)xe_bo_map(bo_a, BUF_BYTES);
    float *p_b = (float *)xe_bo_map(bo_b, BUF_BYTES);
    float *p_c = (float *)xe_bo_map(bo_c, BUF_BYTES);

    if (!p_isa || !p_batch || !p_sync || !p_a || !p_b || !p_c) {
        fprintf(stderr, "BO map failed\n");
        return 1;
    }

    // Bind all BOs into PPGTT
    if (xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_MAP, bo_isa,   VA_ISA,   4096) ||
        xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_MAP, bo_batch, VA_BATCH, 4096) ||
        xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_MAP, bo_sync,  VA_SYNC,  4096) ||
        xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_MAP, bo_a,     VA_A,     BUF_BYTES) ||
        xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_MAP, bo_b,     VA_B,     BUF_BYTES) ||
        xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_MAP, bo_c,     VA_C,     BUF_BYTES)) {
        fprintf(stderr, "VM_BIND failed: errno=%d\n", errno);
        return 1;
    }

    // Snapshot the CPU reference before giving the GPU access to the inputs.
    float reference[N];
    for (uint32_t i = 0; i < N; ++i) {
        p_a[i] = (float)i * 0.5f + 1.25f;
        p_b[i] = (float)(N - i) * 0.25f - 3.5f;
        reference[i] = p_a[i] + p_b[i];
        p_c[i] = -99999.0f; // sentinel proving GPU overwrote every element
    }
    memset(p_isa, 0, 4096);
    memcpy(p_isa, bin.binary, bin.binary_size);
    p_sync[0] = 0; // user fence slot at VA_SYNC + 0
    p_sync[1] = 0; // COMPUTE_WALKER PostSync slot at VA_SYNC + 8

    memset(p_batch, 0, 4096);
    size_t batch_bytes = emit_compute_batch(p_batch, &bin, VA_ISA, VA_A, VA_B, VA_C,
                                            VA_SYNC + 8, GROUPS_X);

    // Flush CPU caches to memory before GPU execution (UMA PAT 3 WB)
    cpu_clflush_range(p_a, BUF_BYTES);
    cpu_clflush_range(p_b, BUF_BYTES);
    cpu_clflush_range(p_c, BUF_BYTES);
    cpu_clflush_range(p_isa, 4096);
    cpu_clflush_range(p_batch, 4096);
    cpu_clflush_range(p_sync, 64);

    // 4. Create COMPUTE exec queue on GT0 (7D55 CCS0)
    struct drm_xe_engine_class_instance ei = {
        .engine_class = DRM_XE_ENGINE_CLASS_COMPUTE,
        .engine_instance = 0,
        .gt_id = 0,
    };
    struct drm_xe_exec_queue_create q = {
        .width = 1,
        .num_placements = 1,
        .vm_id = vm_id,
        .instances = (uint64_t)(uintptr_t)&ei,
    };
    if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q) != 0) {
        fprintf(stderr, "EXEC_QUEUE_CREATE(CCS0) failed: errno=%d\n", errno);
        return 1;
    }

    // 5. Submit native COMPUTE_WALKER batch & wait on hardware user fence
    double t_sub0 = now_ms();
    struct drm_xe_sync uf = {
        .type = DRM_XE_SYNC_TYPE_USER_FENCE,
        .flags = DRM_XE_SYNC_FLAG_SIGNAL,
        .addr = VA_SYNC,
        .timeline_value = 0x55AA0001ull,
    };
    struct drm_xe_exec ex = {
        .exec_queue_id = q.exec_queue_id,
        .num_syncs = 1,
        .syncs = (uint64_t)(uintptr_t)&uf,
        .address = VA_BATCH,
        .num_batch_buffer = 1,
    };
    if (xe_ioctl(DRM_IOCTL_XE_EXEC, &ex) != 0) {
        fprintf(stderr, "DRM_IOCTL_XE_EXEC failed: errno=%d\n", errno);
        return 1;
    }
    double t_sub1 = now_ms();

    struct drm_xe_wait_user_fence w = {
        .addr = (uint64_t)(uintptr_t)&p_sync[0],
        .op = DRM_XE_UFENCE_WAIT_OP_EQ,
        .flags = 0,
        .value = 0x55AA0001ull,
        .mask = ~0ull,
        .timeout = 2000000000ll, // 2s relative
        .exec_queue_id = q.exec_queue_id,
    };
    int wrc = xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE, &w);
    double t_done = now_ms();
    if (wrc != 0) {
        fprintf(stderr, "WAIT_USER_FENCE failed: errno=%d fence=0x%llx postsync=0x%llx\n",
                errno, (unsigned long long)p_sync[0], (unsigned long long)p_sync[1]);
        return 1;
    }

    // Invalidate CPU cache lines before reading back GPU results
    cpu_clflush_range(p_c, BUF_BYTES);
    cpu_clflush_range(p_sync, 64);

    // 6. Element-by-element verification against CPU reference
    uint32_t mismatches = 0;
    float max_err = 0.0f;
    for (uint32_t i = 0; i < N; ++i) {
        float expect = reference[i];
        float got = p_c[i];
        float diff = fabsf(got - expect);
        if (!isfinite(diff)) max_err = INFINITY;
        else if (diff > max_err) max_err = diff;
        if (got != expect) {
            if (mismatches < 8) {
                fprintf(stderr, "  MISMATCH[%u]: a=%f b=%f expect=%f got=%f\n",
                        i, p_a[i], p_b[i], expect, got);
            }
            mismatches++;
        }
    }

    uint64_t fence_val = p_sync[0];
    uint64_t postsync_val = p_sync[1];
    uint32_t simd_size = bin.simd_size;
    uint32_t binary_size = bin.binary_size;
    uint8_t gen_local_id = bin.generate_local_id;
    double compile_ms = bin.compile_ms;
    image_audit_t images = audit_loaded_images();

    // 7. Clean teardown & timing
    double t_rel0 = now_ms();
    struct drm_xe_exec_queue_destroy qd = { .exec_queue_id = q.exec_queue_id };
    xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &qd);
    xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, VA_ISA,   4096);
    xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, VA_BATCH, 4096);
    xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, VA_SYNC,  4096);
    xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, VA_A,     BUF_BYTES);
    xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, VA_B,     BUF_BYTES);
    xe_vm_bind_bo(vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, VA_C,     BUF_BYTES);
    xe_bo_unmap(bo_isa, p_isa);     xe_bo_close(bo_isa);
    xe_bo_unmap(bo_batch, p_batch); xe_bo_close(bo_batch);
    xe_bo_unmap(bo_sync, (void *)(uintptr_t)p_sync); xe_bo_close(bo_sync);
    xe_bo_unmap(bo_a, p_a);         xe_bo_close(bo_a);
    xe_bo_unmap(bo_b, p_b);         xe_bo_close(bo_b);
    xe_bo_unmap(bo_c, p_c);         xe_bo_close(bo_c);
    struct drm_xe_vm_destroy vmd = { .vm_id = vm_id };
    xe_ioctl(DRM_IOCTL_XE_VM_DESTROY, &vmd);
    IOServiceClose(g_conn);
    nm_intel_cs_binary_dispose(&bin);
    nm_air_module_dispose(&mod);
    nm_metallib_dispose(&lib);
    free(fbuf);
    double t_rel1 = now_ms();

    printf("=== Stage 1.1 Native Intel Xe-LPG Compute Live Verification ===\n");
    printf("  device       : %04llx:%04llx (rev 0x%02llx) CCS0\n",
           (unsigned long long)pci[0], (unsigned long long)pci[1], (unsigned long long)pci[2]);
    printf("  pipeline     : .metallib -> AIR Bitcode -> NIR -> Intel Xe-LPG ISA (SIMD%u, %uB, gen_lid=0x%x) -> gen125 COMPUTE_WALKER (%zuB)\n",
           simd_size, binary_size, gen_local_id, batch_bytes);
    printf("  dyld_audit   : zero_vulkan=%s zero_libLLVM=%s zero_nvmtl=%s\n",
           images.vulkan ? "false" : "true", images.llvm ? "false" : "true", images.nvmtl ? "false" : "true");
    printf("  hw_sync      : user_fence=0x%llx postsync=0x%llx\n",
           (unsigned long long)fence_val, (unsigned long long)postsync_val);
    printf("  verify       : %u/%u exact matches (mismatches=%u, max_err=%g)\n",
           N - mismatches, N, mismatches, max_err);
    printf("  timings_ms   : compile=%.3f submit=%.3f gpu_wait=%.3f teardown=%.3f\n",
           compile_ms, t_sub1 - t_sub0, t_done - t_sub1, t_rel1 - t_rel0);

    return (mismatches == 0 && fence_val == uf.timeline_value && postsync_val == 0xC0FFEE123456789Aull && audit_passed(images)) ? 0 : 1;
}
