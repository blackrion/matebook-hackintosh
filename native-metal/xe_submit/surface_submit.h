// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/air_render.h"
#include "surface_layout.h"
#include <IOSurface/IOSurfaceRef.h>
#include <time.h>

static IOSurfaceRef create_target(bool tiled) {
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) return NULL;
    CFStringRef keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                          kIOSurfaceBytesPerRow, kIOSurfacePixelFormat};
    int values[] = {SIDE, RT_HEIGHT, RT_BPP, SIDE * RT_BPP, tiled ? 0 : RT_BPP == 8 ? 0x52476841 : 0x42475241}; // Tile4 is opaque storage, never advertise linear BGRA
    for (unsigned i = 0; i < sizeof(values)/sizeof(values[0]); i++) {
        CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &values[i]);
        if (!n) { CFRelease(props); return NULL; }
        CFDictionarySetValue(props, keys[i], n);
        CFRelease(n);
    }
    IOSurfaceRef surface = IOSurfaceCreate(props);
    CFRelease(props);
    return surface;
}

static int bind_surface(uint32_t vm, void *ptr, uint64_t address) {
    struct drm_xe_vm_bind b = {.vm_id = vm, .num_binds = 1};
    b.bind.op = DRM_XE_VM_BIND_OP_MAP_USERPTR;
    b.bind.userptr = (uintptr_t)ptr;
    b.bind.addr = address;
    b.bind.range = RT_BYTES;
    b.bind.pat_index = 3; // MTL coherent WB
    return xe_ioctl(DRM_IOCTL_XE_VM_BIND, &b);
}

typedef struct {
    uint32_t (*background)(bool);
    uint32_t (*texel)(unsigned, unsigned);
    bool (*verify)(const uint32_t *, bool, bool);
    void (*uniforms)(uint8_t *, unsigned);
    unsigned draws;
    bool (*verify_mrt)(const uint32_t *, const float *);
    level_writer fill_level;
    uint32_t (*copy_source)(unsigned, unsigned);
    bool (*verify_stencil)(const uint8_t *);
    void (*init_target)(void *);
    const uint8_t *resolve_commands;
    bool compute_resolve;
    uint64_t arena_va, surface_va[4]; // zero selects the fixed fixture layout
    IOSurfaceRef input;
    IOSurfaceRef overlay;
    bool tiled_second;
    bool (*verify_four)(unsigned, const uint32_t *, const float *);
} scene;

// A scene can submit several draws between the outer script snapshots.
static bool counters_unchanged(void) {
    return !getenv("NM_COUNTER_BASE") ||
        system("python3 native-metal/tests/check_counters.py \"$NM_COUNTER_BASE\"") == 0;
}

#ifdef NM_OLED
#include "oled_frames.h"
#endif

static int submit(const uint8_t *image, bool textured, bool tiled, const scene *test, bool compute) {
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


    const uint64_t arena=test->arena_va ? test->arena_va : BASE;
    uint64_t address[4];
    for (unsigned j=0;j<4;j++)
        address[j]=test->surface_va[j] ? test->surface_va[j] : arena+RT+j*RT_BYTES;
    bool copy = test->copy_source != NULL;
    printf("device %04llx:%04llx rev 0x%02llx %s\n", pci[0], pci[1], pci[2], copy ? "BCS0" : compute ? "CCS0" : "RCS0");
    int status = 1;
    uint32_t bo = 0;
    uint8_t *mem = NULL;
    bool bound = false;
    unsigned imported = 0, targets = test->verify_four ? 4 : copy ? 3 : test->verify_mrt ? 2 : 1;
    // The IOSurface occupies the entire RT range. No shadow GEM backing.
    const unsigned bo_size = textured && (test->surface_va[0] || !tiled || test->uniforms || test->input) ? RT : BYTES;
    IOSurfaceRef io[4] = {0};
    void *pixels[4] = {0};
    if ((test->verify_four && (copy || compute || bo_size != RT || test->input || test->overlay)) ||
        (copy && (bo_size != RT || compute || tiled || test->verify_mrt)) ||
        (test->verify_stencil && (bo_size != RT || RT < Z_OFFSET + SIDE * SIDE)) ||
        (test->verify_mrt && (bo_size != RT || compute || tiled || RT < Z_OFFSET + RT_BYTES))) {
        IOServiceClose(g_conn);
        return 1;
    }
    struct drm_xe_vm_create vm = {0};
    struct drm_xe_engine_class_instance engine = {
        .engine_class = copy ? DRM_XE_ENGINE_CLASS_COPY :
                        compute ? DRM_XE_ENGINE_CLASS_COMPUTE : DRM_XE_ENGINE_CLASS_RENDER,
        .engine_instance = 0, .gt_id = 0,
    };
    struct drm_xe_exec_queue_create q = {
        .width = 1, .num_placements = 1, .instances = (uintptr_t)&engine,
    };
    if (xe_ioctl(DRM_IOCTL_XE_VM_CREATE, &vm)) { perror("VM_CREATE"); goto done; }
    q.vm_id = vm.vm_id;
    bo = xe_bo_create(bo_size);
    if (!bo || !(mem = xe_bo_map(bo, bo_size))) goto done;
    if (xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_MAP, bo, arena, bo_size)) {
        perror("VM_BIND"); goto done;
    }
    bound = true;
    memcpy(mem, image, bo_size);
    cpu_clflush_range(mem, bo_size);
    pixels[0] = mem + RT;
    for (unsigned j = 0; bo_size == RT && j < targets; j++) {
        bool opaque = copy ? j == 1 : tiled || (j && test->tiled_second);
        io[j] = create_target(opaque);
        if (copy && io[j] && !opaque && IOSurfaceGetPixelFormat(io[j]) != 0x42475241) goto done;
        if (!io[j] || IOSurfaceGetWidth(io[j]) != SIDE || IOSurfaceGetHeight(io[j]) != RT_HEIGHT ||
            (RT_BPP == 8 && (IOSurfaceGetPixelFormat(io[j]) != 0x52476841 ||
            IOSurfaceGetBytesPerElement(io[j]) != 8)) || IOSurfaceGetBytesPerRow(io[j]) != SIDE * RT_BPP ||
            IOSurfaceGetAllocSize(io[j]) < RT_BYTES || IOSurfaceLock(io[j], 0, NULL)) goto done;
        pixels[j] = IOSurfaceGetBaseAddress(io[j]);
        if (pixels[j]) {
            for (unsigned i = 0; i < RT_BYTES / 4; i++)
                ((uint32_t *)pixels[j])[i] = copy && !j ? test->copy_source(i % SIDE,i / SIDE) : test->background(opaque);
            if (test->init_target) test->init_target(pixels[j]);
            cpu_clflush_range(pixels[j], RT_BYTES);
        }
        if (IOSurfaceUnlock(io[j], 0, NULL) || !pixels[j] || ((uintptr_t)pixels[j] & 4095)) goto done;
        if (bind_surface(vm.vm_id, pixels[j], address[j])) { perror("MAP_USERPTR"); goto done; }
        imported++;
        printf("IOSurface id=%u pitch=%zu MAP_USERPTR\n", IOSurfaceGetID(io[j]),
               IOSurfaceGetBytesPerRow(io[j]));
    }
    if (test->input) {
        void *base = IOSurfaceGetBaseAddress(test->input);
        if (imported != 1 || !base || ((uintptr_t)base & 4095) ||
            IOSurfaceGetAllocSize(test->input) < RT_BYTES || bind_surface(vm.vm_id,base,address[1])) goto done;
        imported++;
    }
    if (test->overlay) {
        void *base = IOSurfaceGetBaseAddress(test->overlay);
        if (imported != 2 || !base || ((uintptr_t)base & 4095) ||
            IOSurfaceGetAllocSize(test->overlay) < RT_BYTES || bind_surface(vm.vm_id,base,address[2])) goto done;
        imported++;
    }
    if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q)) { perror("EXEC_QUEUE_CREATE"); goto done; }
    volatile uint64_t *sync = (volatile uint64_t *)(mem + SYNC);
    struct drm_xe_sync uf = {
        .type = DRM_XE_SYNC_TYPE_USER_FENCE, .flags = DRM_XE_SYNC_FLAG_SIGNAL,
        .addr = arena + SYNC, .timeline_value = 0x55aa0002,
    };
    struct drm_xe_exec ex = {
        .exec_queue_id = q.exec_queue_id, .num_syncs = 1, .syncs = (uintptr_t)&uf,
        .address = arena + BATCH, .num_batch_buffer = 1,
    };
    struct drm_xe_wait_user_fence wait = {
        .addr = (uintptr_t)sync, .op = DRM_XE_UFENCE_WAIT_OP_EQ,
        .value = uf.timeline_value, .mask = ~0ull, .timeout = 2000000000ll,
        .exec_queue_id = q.exec_queue_id,
    };
#ifdef NM_OLED
    if (!oled_frames(&ex,&wait,&uf,sync,test->overlay ? 60 : 1)) goto done;
#else
    for (unsigned pass = 0; pass < (test->resolve_commands ? 2u : 1u); pass++) {
        if (pass) {
            if (compute && !test->compute_resolve) {
                struct drm_xe_exec_queue_destroy destroy = {.exec_queue_id=q.exec_queue_id};
                if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY,&destroy)) goto done;
                q.exec_queue_id=0;
                engine.engine_class=DRM_XE_ENGINE_CLASS_RENDER;
                if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_CREATE,&q)) goto done;
                wait.exec_queue_id=ex.exec_queue_id=q.exec_queue_id;
                puts("RCS0 sampling CCS0 storage in the same VM");
            }
            // Replace only the command, shader and state pages after the first
            // fence. The texture allocation remains resident and untouched.
            if (copy || bo_size != RT || SYNC + 4096 > (compute ? TEX : Z_OFFSET)) goto done;
            memcpy(mem, test->resolve_commands, SYNC + 4096);
            cpu_clflush_range(mem, SYNC + 4096);
            wait.value = ++uf.timeline_value;
            wait.timeout = 2000000000ll;
        }
        if (!counters_unchanged()) goto done;
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC);
        if (xe_ioctl(DRM_IOCTL_XE_EXEC, &ex)) { perror("EXEC"); goto done; }
        int rc = xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE, &wait);
        printf("EXEC to fence %.3f us\n", (clock_gettime_nsec_np(CLOCK_MONOTONIC)-start)/1000.0);
        if (rc) perror("WAIT_USER_FENCE");
        cpu_clflush_range(sync, 64);
        printf("draws=%u EXEC=1 user_fence=0x%llx postsync=0x%llx\n", test->draws, sync[0], sync[1]);
        if (copy) printf("BCS0 first PostSync=0x%llx\n",sync[2]);
        if (!counters_unchanged()) goto done;
        if ((copy && sync[2] != 1) || rc || sync[0] != uf.timeline_value || sync[1] != POST) goto done;
    }
#endif
    if (test->verify_stencil) {
        cpu_clflush_range(mem + Z_OFFSET, SIDE * SIDE);
        if (!test->verify_stencil(mem + Z_OFFSET)) goto done;
    }
    status = 0;
    for (unsigned j = copy ? 1 : 0; j < targets; j++) {
        if (io[j] && IOSurfaceLock(io[j], kIOSurfaceLockReadOnly, NULL)) { status = 1; goto done; }
        cpu_clflush_range(pixels[j], RT_BYTES);
        if (!copy && (j || test->verify_four)) cpu_clflush_range(mem + Z_OFFSET, RT_BYTES);
        if ((io[j] && pixels[j] != IOSurfaceGetBaseAddress(io[j])) ||
            !(test->verify_four ? test->verify_four(j,pixels[j],(const float *)(mem+Z_OFFSET)) :
              !copy && j ? test->verify_mrt(pixels[j], (const float *)(mem + Z_OFFSET)) :
                  test->verify(pixels[j], textured, copy ? j == 1 : tiled))) status = 1;
        if (io[j] && IOSurfaceUnlock(io[j], kIOSurfaceLockReadOnly, NULL)) status = 1;
    }
done:
    if (q.exec_queue_id) {
        struct drm_xe_exec_queue_destroy destroy = {.exec_queue_id = q.exec_queue_id};
        if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &destroy)) status = 1;
    }
    for (unsigned j = 0; j < imported; j++)
        if (xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0,
                                  address[j], RT_BYTES)) status = 1;
    if (bound && xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, arena, bo_size)) status = 1;
    xe_bo_unmap(bo, mem);
    xe_bo_close(bo);
    if (vm.vm_id) {
        struct drm_xe_vm_destroy destroy = {.vm_id = vm.vm_id};
        if (xe_ioctl(DRM_IOCTL_XE_VM_DESTROY, &destroy)) status = 1;
    }
    IOServiceClose(g_conn);
    for (unsigned j = 0; j < targets; j++) if (io[j]) CFRelease(io[j]);
    image_audit_t images = audit_loaded_images();
    printf("dyld zero_vulkan=%d zero_libLLVM=%d zero_nvmtl=%d zero_spirv=%d\n",
           !images.vulkan, !images.llvm, !images.nvmtl, !images.spirv);
    return status || !audit_passed(images);
}
