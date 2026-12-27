// SPDX-License-Identifier: MIT
#pragma once
#include "compute_batch.h"
#include <CommonCrypto/CommonDigest.h>
#include "../air/direct.h"

static bool mps_contract(const nm_air_module_t *m, bool fill) {
    if (m->stage != NM_AIR_STAGE_KERNEL || m->arg_count != 4 || m->helper_count) return false;
    for (unsigned i=0; i<4; i++) {
        const nm_air_arg_t *arg = &m->args[i];
        if (arg->type_id >= m->type_count || arg->param_index != i) return false;
        const nm_bc_type_t *t = &m->types[arg->type_id];
        if (i == 3)
            return arg->kind == NM_ARG_THREAD_POSITION_IN_GRID && t->kind == NM_TY_INT && t->bits == 16;
        if (arg->kind != NM_ARG_BUFFER || arg->buffer_index != i || arg->location_global ||
            arg->writable != (i == 0) || t->kind != NM_TY_PTR || t->elem_type >= m->type_count ||
            t->addr_space != (unsigned)(i == 2 || (i == 1 && fill) ? 2 : 1)) return false;
        t = &m->types[t->elem_type];
        if (i == 2 ? (t->kind != NM_TY_INT || t->bits != 16) : t->kind != NM_TY_FLOAT) return false;
    }
    return false;
}

typedef void (*group_reference)(float *input, float *reference, unsigned groups, unsigned lanes);

static int run_compute(int argc, char **argv, group_reference reduce, group_reference histogram) {
    bool fill = argc == 3 && !strcmp(argv[1],"--mps-fill");
    bool lu = argc == 3 && !strcmp(argv[1],"--mps-lu");
    bool update = argc == 3 && !strcmp(argv[1],"--mps-update");
    bool mps = update || lu || fill || (argc == 3 && !strcmp(argv[1],"--mps-copy"));
    bool stack = argc == 3 && !strcmp(argv[1],"--stack");
#ifdef NM_ARGBUF
    const bool argbuf = true;
#else
    const bool argbuf = false;
#endif
    bool offline = argc == 3 && !strcmp(argv[1],(argbuf || reduce || histogram) ? "--offline" : "--check-dispatch");
    bool dispatch = (offline && !argbuf && !reduce && !histogram) || (argc == 3 && !strcmp(argv[1],"--dispatch"));
#ifdef NM_SIMDGROUP
    const char *entry = "simdgroup_ops";
#else
    const char *entry = argbuf ? "arg_scale" : histogram ? "atomic_hist" : reduce ? "slm_reduce" : update ? "MPSMatrixLUUpdate" : lu ? "MPSMatrixLUColumnScale" : fill ? "batchNormSimpleBufferFillFloat" : mps ? "batchNormSimpleBufferCopy" : dispatch ? "dispatch_visible" : stack ? "stack_switch" : "vec_add";
#endif
    const char *path = (argc > 1) ? argv[argc-1] : "/tmp/native-metal-proto/vec_add.metallib";
    enum { N = 4096 };
    const uint32_t LOCAL_X = 64;
    const uint32_t GROUPS_X = N / LOCAL_X;
    const uint64_t BUF_BYTES = N * sizeof(float);

    enum {
        VA_ISA      = 0x00100000ull,
        VA_BATCH    = 0x00200000ull,
        VA_SYNC     = 0x00300000ull,
        VA_A        = 0x01000000ull,
    };
    // Distinct high words make accidental A32 truncation observable.
    const uint64_t VA_B = argbuf ? 0x102000000ull : 0x02000000ull;
    const uint64_t VA_C = argbuf ? 0x203000000ull : 0x03000000ull;
    struct args { uint64_t src, dst; uint32_t count; float scale; };
    _Static_assert(sizeof(struct args)==24 && _Alignof(struct args)==8,"AIR64 Args");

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
    if (!direct(fbuf, (size_t)fsz, &lib)) {
        fprintf(stderr, "metallib parse failed: %s\n", err);
        free(fbuf); return 1;
    }
    const nm_metallib_fn_t *fn = nm_metallib_find(&lib,entry);
    if (!fn) {
        fprintf(stderr, "kernel not found\n");
        nm_metallib_dispose(&lib); free(fbuf); return 1;
    }
    nm_air_module_t mod;
    if (!nm_air_bc_decode(fn->bitcode, fn->bitcode_size, fn->name, &mod, err, sizeof(err))) {
        fprintf(stderr, "AIR decode failed: %s\n", err);
        nm_metallib_dispose(&lib); free(fbuf); return 1;
    }
    if (argbuf) {
        const nm_air_arg_t *a=mod.args;
        if (mod.arg_count!=2 || !a->indirect_buffer || a->buffer_index || a->writable ||
            a->buffer_size!=sizeof(struct args) || a->buffer_align!=_Alignof(struct args) ||
            a->field_count!=4 || mod.args[1].kind!=NM_ARG_THREAD_POSITION_IN_GRID) return 1;
        const unsigned offsets[]={offsetof(struct args,src),offsetof(struct args,dst),
                                  offsetof(struct args,count),offsetof(struct args,scale)};
        for (unsigned i=0;i<4;i++)
            if (a->fields[i].id!=i || a->fields[i].offset!=offsets[i] ||
                a->fields[i].pointer!=(i<2) || a->fields[i].size!=(i<2 ? 8u : 4u)) return 1;
        printf("AIR64 Args buffer(0) size=24 align=8 offsets=0,8,16,20 src=%llx dst=%llx\n",VA_B,VA_C);
    }
    if (lu || update) {
        // Pin the complete 25G342 AIR, including buffer indices and byte-stride ABI.
        static const unsigned char expected[CC_SHA256_DIGEST_LENGTH] = {
            0x1a,0x2f,0x7e,0x70,0xf2,0x27,0xdf,0x29,0x0d,0x90,0xa4,0xc5,0xe2,0x62,0xcd,0x05,
            0xe5,0x14,0xe5,0x97,0xb5,0x3c,0x7b,0x6e,0x6c,0x32,0xb4,0xd2,0x69,0xe8,0x7a,0x56
        };
        static const unsigned char rank_one[CC_SHA256_DIGEST_LENGTH] = {
            0xf3,0x3b,0x43,0x83,0x6d,0xd9,0xfe,0x0f,0x1c,0x7b,0xfe,0xd0,0x45,0x6f,0x3c,0xc1,
            0x2a,0x00,0xf3,0x94,0x99,0x2e,0x32,0x19,0x6e,0xc1,0x4a,0x91,0x4d,0x7a,0x36,0x50
        };
        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        if (fn->bitcode_size > UINT32_MAX ||
            !CC_SHA256(fn->bitcode,(CC_LONG)fn->bitcode_size,digest) ||
            memcmp(digest,update ? rank_one : expected,sizeof(digest))) return 1;
    } else if (mps && !mps_contract(&mod,fill)) return 1;
    nm_air_module_t targets[2] = {0};
    if (dispatch) {
        for (unsigned i=0; i<2; i++) {
            const nm_metallib_fn_t *target = nm_metallib_find(&lib,i ? "subtract_values" : "add_values");
            if (!target || !nm_air_bc_decode(target->bitcode,target->bitcode_size,target->name,
                                              targets+i,err,sizeof(err))) return 1;
        }
        mod.visible = targets;
        mod.visible_count = 2;
        if (offline) {
            // The second entry must be type checked even if slot zero is valid.
            uint32_t saved = targets[1].kernel_fn_type_id;
            targets[1].kernel_fn_type_id = targets[1].types[saved].elem_type;
            nm_intel_cs_binary_t rejected;
            bool accepted = nm_compile_air_to_intel_cs(&mod,LOCAL_X,&rejected,err,sizeof(err));
            nm_intel_cs_binary_dispose(&rejected);
            if (accepted || !strstr(err,"visible signature mismatch")) return 1;
            targets[1].kernel_fn_type_id = saved;
        }
    }
    nm_intel_cs_binary_t bin;
    if (!nm_compile_air_to_intel_cs(&mod, LOCAL_X, &bin, err, sizeof(err))) {
        fprintf(stderr, "AIR->NIR->Intel Xe-LPG compile failed: %s\n", err);
        nm_air_module_dispose(&mod); nm_metallib_dispose(&lib); free(fbuf); return 1;
    }

    for (unsigned i=0; i<mod.visible_count; i++) nm_air_module_dispose(targets+i);
    if (bin.scratch_bytes || bin.binary_size > 4096 || bin.prog_offset >= bin.binary_size ||
        !bin.uses_inline_data || bin.num_buffers != (argbuf ? 1u : update ? 2u : 3u) || bin.push_size != 0 ||
        bin.local_size[0] != LOCAL_X || bin.local_size[1] != 1 || bin.local_size[2] != 1) {
        fprintf(stderr, "compiled kernel does not fit the Stage 1.1 walker\n");
        return 1;
    }

#ifdef NM_SIMDGROUP
    const char *request = getenv("INTEL_SIMD_DEBUG");
    printf("simdgroup_ops SIMD%u ISA=%uB\n",bin.simd_size,bin.binary_size);
    if (request && strcmp(request,bin.simd_size == 16 ? "cs16" : "cs32")) return 1;
    if ((bin.simd_size != 16 && bin.simd_size != 32) || bin.shared_bytes || bin.uses_barrier) return 1;
#else
    if (reduce) {
        printf("SLM bytes=%u preferred=%u barrier=%u threads=%u SIMD%u\n",
               bin.shared_bytes,bin.preferred_slm,bin.uses_barrier,bin.threads_per_tg,bin.simd_size);
        if (bin.shared_bytes != 256 || !bin.uses_barrier || bin.threads_per_tg < 2 ||
            bin.preferred_slm < SLM_ENCODES_16K || bin.preferred_slm > SLM_ENCODES_128K) return 1;
    } else if (bin.shared_bytes || bin.uses_barrier) return 1;
#endif
    if (offline) {
        if (argbuf || reduce || histogram) {
            uint32_t batch[1024];
            if (!emit_compute_batch(batch,&bin,VA_ISA,VA_A,argbuf ? 0 : VA_B,argbuf ? 0 : VA_C,VA_SYNC+8,GROUPS_X,1,0)) return 1;
        } else printf("dispatch_visible: slot 1 mismatch rejected, valid table ISA=%uB\n",bin.binary_size);
        nm_intel_cs_binary_dispose(&bin);
        nm_air_module_dispose(&mod);
        nm_metallib_dispose(&lib);
        free(fbuf);
        return !audit_passed(audit_loaded_images());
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
        float x = p_a[i], y = p_b[i];
        reference[i] = x+y;
        if (dispatch) {
            // Different per lane, supplied after compilation. Both targets run within each SIMD group.
            unsigned slot = (i ^ (i >> 4)) & 1;
            p_b[i] = slot;
            reference[i] = slot == 0 ? x+3.5f : x-3.5f;
        } else if (stack) {
            float values[] = {x < 512 ? x-y : x, y < 256 ? x+y : y,
                              x+y < 1536 ? y : x+y, x-y < 0 ? x : x-y};
            float t = values[(i >> 2) & 3];
            switch (i & 7) {
            case 0: reference[i] = t*x; break;
            case 2: reference[i] = t+y; break;
            case 5: reference[i] = t*y; break;
            default: reference[i] = t-x; break;
            }
        }
        p_c[i] = -99999.0f; // sentinel proving GPU overwrote every element
    }
    if (histogram) {
        memset(p_c,0,18*sizeof(uint32_t));
        histogram(p_a,reference,GROUPS_X,LOCAL_X);
    }
#ifdef NM_SIMDGROUP
    for (unsigned i = 0; i < N; i++) p_b[i] = (i % bin.simd_size) / 32.f;
    reduce(p_a,reference,N / bin.simd_size,bin.simd_size);
#else
    if (reduce) reduce(p_a,reference,GROUPS_X,LOCAL_X);
#endif
    const uint16_t length = N-17;
    enum { ROWS = N/2-17 };
    enum { UPDATE_ROWS=503, STRIDE=8, FIRST=3 };
    if (update) {
        // Offset the pivot so that column 1 and every float4 row are aligned.
        const uint32_t params[] = {UPDATE_ROWS,5,STRIDE*sizeof(float)};
        memcpy(p_b,params,sizeof(params));
        for (unsigned i=0;i<N;i++)
            reference[i]=p_c[i]=((int)(i*37%251)-125)*0.0625f;
        for (unsigned row=1;row<UPDATE_ROWS;row++)
            for (unsigned col=1;col<=4;col++)
                reference[FIRST+row*STRIDE+col] -= p_c[FIRST+row*STRIDE]*p_c[FIRST+col];
    } else if (lu) {
        const uint32_t params[] = {ROWS,1,2*sizeof(float)};
        memcpy(p_a,params,sizeof(params));
        // Interleave untouched padding with a strided in-place column.
        for (unsigned i=0; i<N; i++) {
            float input = i ? ((int)((i*4051u) & (N-1))-2048)*0.03125f+0.015625f : -4.f;
            p_c[i] = input;
            reference[i] = i && !(i&1) && i/2 < ROWS ? input / -4.f : input;
        }
    } else if (mps) {
        memcpy(p_a,&length,sizeof(length));
        for (unsigned i=0; i<N; i++) {
            p_b[i] = ((int)((i*4051u) & (N-1))-2048) * 0.03125f + 0.015625f;
            reference[i] = i < length ? p_b[fill ? 0 : i] : -99999.0f;
        }
    }
    if (argbuf) {
        const struct args args={VA_B,VA_C,N,-1.5f};
        memcpy(p_a,&args,sizeof(args));
        for (unsigned i=0;i<N;i++) reference[i]=p_b[i]*args.scale;
    }
    memset(p_isa, 0, 4096);
    memcpy(p_isa, bin.binary, bin.binary_size);
    p_sync[0] = 0; // user fence slot at VA_SYNC + 0
    p_sync[1] = 0; // COMPUTE_WALKER PostSync slot at VA_SYNC + 8

    memset(p_batch, 0, 4096);
    size_t batch_bytes = emit_compute_batch(p_batch, &bin, VA_ISA, update ? VA_C+FIRST*sizeof(float) : mps ? VA_C : VA_A, argbuf ? 0 : VA_B, argbuf ? 0 : mps ? VA_A : VA_C,
                                            VA_SYNC + 8, GROUPS_X, 1, 0);

    if (!batch_bytes || batch_bytes > 4096) return 1;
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
        if (histogram) {
            uint32_t got, want;
            memcpy(&got,p_c+i,sizeof(got));
            memcpy(&want,reference+i,sizeof(want));
            if (got != want && mismatches++ < 8)
                fprintf(stderr,"word %u expected %u got %u\n",i,want,got);
            continue;
        }
        float expect = reference[i];
        float got = p_c[i];
        float diff = fabsf(got - expect);
        if (!isfinite(diff)) max_err = INFINITY;
        else if (diff > max_err) max_err = diff;
        if (memcmp(&got,&expect,sizeof(got))) {
            if (mismatches < 8) {
                fprintf(stderr, "  MISMATCH[%u]: a=%f b=%f expect=%f got=%f\n",
                        i, p_a[i], p_b[i], expect, got);
            }
            mismatches++;
        }
    }

    if (histogram && !mismatches) {
        uint32_t totals[2];
        memcpy(totals,p_c+16,sizeof(totals));
        printf("CCS0 %u threads 16/16 exact max=%u sum=%u tail=%u intact\n",N,totals[0],totals[1],N-18);
    }
    if (reduce && !mismatches)
        printf("SLM %u/%u exact groups max_err=%g tail=%u intact\n",GROUPS_X,GROUPS_X,max_err,N-GROUPS_X);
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

    printf("=== Native Intel Xe-LPG Compute %s ===\n",entry);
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
    if (update && !mismatches) printf("  MPSMatrixLUUpdate %u updated, %u unchanged\n",4*(UPDATE_ROWS-1),N-4*(UPDATE_ROWS-1));
    else if (lu && !mismatches) printf("  LU column    : %u scaled, pivot and %u guards intact\n",ROWS-1,N-ROWS);
    else if (mps && !mismatches) printf("  bitwise      : %u overwritten, %u tail sentinels intact\n",length,N-length);
    printf("  timings_ms   : compile=%.3f submit=%.3f gpu_wait=%.3f teardown=%.3f\n",
           compile_ms, t_sub1 - t_sub0, t_done - t_sub1, t_rel1 - t_rel0);

    return (mismatches == 0 && fence_val == uf.timeline_value && postsync_val == 0xC0FFEE123456789Aull && audit_passed(images)) ? 0 : 1;
}
