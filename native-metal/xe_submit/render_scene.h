// SPDX-License-Identifier: MIT
#pragma once
#include "../compiler/air_render.h"
#include "render_batch.h"
#include <IOSurface/IOSurfaceRef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool compile_library(const char *path, bool textured, bool layers, nm_render_program *p) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return false; }
    uint8_t data[65536];
    size_t size = fread(data, 1, sizeof(data), fp);
    fclose(fp);
    char err[256] = {0};
    nm_metallib_t lib = {0};
    nm_air_module_t m[2] = {0};
    bool ok = nm_metallib_parse(data, size, &lib, err, sizeof(err));
    for (unsigned i = 0; ok && i < 2; i++) {
        const nm_metallib_fn_t *f = nm_metallib_find(&lib, layers ?
            (i ? "composite_fs" : "composite_vs") : textured ?
            (i ? "tex_fs" : "tex_vs") : (i ? "tri_fs" : "tri_vs"));
        ok = f && f->stage == i && nm_air_bc_decode(f->bitcode, f->bitcode_size,
                    f->name, &m[i], err, sizeof(err)) && m[i].stage == i;
        if (ok) printf("AIR %s: %u instructions, %u helpers\n", f->name, m[i].inst_count, m[i].helper_count);
    }
    if (ok && layers) {
        unsigned mask = 0;
        for (unsigned stage = 0; stage < 2; stage++) {
            bool bound = false;
            for (unsigned j = 0; j < m[stage].arg_count; j++) {
                const nm_air_arg_t *arg = &m[stage].args[j];
                if (arg->kind != NM_ARG_BUFFER) continue;
                if (arg->buffer_index != stage || bound) ok = false;
                bound = true;
            }
            if (!bound) ok = false;
            for (unsigned j = 0; j < m[stage].inst_count; j++)
                mask |= 1u << m[stage].insts[j].kind;
        }
        unsigned required = (1u << NM_OP_GEP) | (1u << NM_OP_LOAD) | (1u << NM_OP_CMP) |
                            (1u << NM_OP_SELECT) | (1u << NM_OP_BR) | (1u << NM_OP_PHI);
        if ((mask & required) != required) ok = false;
        if (!ok) snprintf(err,sizeof(err),"unexpected layer bindings or AIR control flow");
    }
    if (ok) ok = nm_compile_render(&m[0], &m[1], p);
    if (!ok) fprintf(stderr, "Graphics compilation failed: %s\n", err);
    for (unsigned i = 0; i < 2; i++) nm_air_module_dispose(&m[i]);
    nm_metallib_dispose(&lib);
    return ok;
}

// 128-byte x 32-row Tile4. Each 512-byte block contains two rows of
// four 4x4-pixel cache lines. Return a dword index, not a byte offset.
static unsigned tile4_index(unsigned x, unsigned y) {
    unsigned tile = (y / 32) * (SIDE / 32) + x / 32;
    unsigned block = (y % 32 / 8) * 2 + x % 32 / 16;
    unsigned line = (y % 8 / 4) * 4 + x % 16 / 4;
    return tile * 1024 + block * 128 + line * 16 + (y % 4) * 4 + x % 4;
}

// Empirical 7D55 RGBA8 nearest sample -> R10G10B10A2 blend input.
// Transition points measured at full alpha, checked at 1/3 and 2/3.
static unsigned quantize(unsigned c, unsigned max) {
    return max == 1023 ? 4*c + (c >= 43) + (c >= 130) + (c >= 214)
                       : (c*max + 127) / 255;
}

static IOSurfaceRef create_target(bool tiled) {
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) return NULL;
    CFStringRef keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                          kIOSurfaceBytesPerRow, kIOSurfacePixelFormat};
    int values[] = {SIDE, SIDE, 4, SIDE * 4, tiled ? 0 : 0x42475241}; // Tile4 is opaque storage, never advertise linear BGRA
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

static int bind_surface(uint32_t vm, void *ptr) {
    struct drm_xe_vm_bind b = {.vm_id = vm, .num_binds = 1};
    b.bind.op = DRM_XE_VM_BIND_OP_MAP_USERPTR;
    b.bind.userptr = (uintptr_t)ptr;
    b.bind.addr = BASE + RT;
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
} scene;

// A scene can submit several draws between the outer script snapshots.
static bool counters_unchanged(void) {
    return !getenv("NM_COUNTER_BASE") ||
        system("python3 native-metal/tests/check_counters.py \"$NM_COUNTER_BASE\"") == 0;
}

static int submit(const uint8_t *image, bool textured, bool tiled, const scene *test) {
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


    printf("device %04llx:%04llx rev 0x%02llx RCS0\n", pci[0], pci[1], pci[2]);
    int status = 1;
    uint32_t bo = 0;
    uint8_t *mem = NULL;
    bool bound = false, imported = false;
    // The IOSurface occupies the entire RT range. No shadow GEM backing.
    const unsigned bo_size = textured && (!tiled || test->uniforms) ? RT : BYTES;
    IOSurfaceRef io = NULL;
    void *pixels = NULL;
    struct drm_xe_vm_create vm = {0};
    struct drm_xe_engine_class_instance engine = {.engine_class = DRM_XE_ENGINE_CLASS_RENDER};
    struct drm_xe_exec_queue_create q = {
        .width = 1, .num_placements = 1, .instances = (uintptr_t)&engine,
    };
    if (xe_ioctl(DRM_IOCTL_XE_VM_CREATE, &vm)) { perror("VM_CREATE"); goto done; }
    q.vm_id = vm.vm_id;
    bo = xe_bo_create(bo_size);
    if (!bo || !(mem = xe_bo_map(bo, bo_size))) goto done;
    if (xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_MAP, bo, BASE, bo_size)) {
        perror("VM_BIND"); goto done;
    }
    bound = true;
    memcpy(mem, image, bo_size);
    cpu_clflush_range(mem, bo_size);
    pixels = mem + RT;
    if (textured && (!tiled || test->uniforms)) {
        io = create_target(tiled);
        if (!io || IOSurfaceGetBytesPerRow(io) != SIDE * 4 ||
            IOSurfaceGetAllocSize(io) < RT_BYTES || IOSurfaceLock(io, 0, NULL)) goto done;
        pixels = IOSurfaceGetBaseAddress(io);
        if (pixels) {
            for (unsigned i = 0; i < SIDE * SIDE; i++)
                ((uint32_t *)pixels)[i] = test->background(tiled);
            cpu_clflush_range(pixels, RT_BYTES);
        }
        if (IOSurfaceUnlock(io, 0, NULL) || !pixels || ((uintptr_t)pixels & 4095)) goto done;
        if (bind_surface(vm.vm_id, pixels)) { perror("MAP_USERPTR"); goto done; }
        imported = true;
        printf("IOSurface id=%u pitch=%zu MAP_USERPTR\n", IOSurfaceGetID(io),
               IOSurfaceGetBytesPerRow(io));
    }
    if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q)) { perror("RCS0"); goto done; }
    volatile uint64_t *sync = (volatile uint64_t *)(mem + SYNC);
    struct drm_xe_sync uf = {
        .type = DRM_XE_SYNC_TYPE_USER_FENCE, .flags = DRM_XE_SYNC_FLAG_SIGNAL,
        .addr = BASE + SYNC, .timeline_value = 0x55aa0002,
    };
    struct drm_xe_exec ex = {
        .exec_queue_id = q.exec_queue_id, .num_syncs = 1, .syncs = (uintptr_t)&uf,
        .address = BASE + BATCH, .num_batch_buffer = 1,
    };
    struct drm_xe_wait_user_fence wait = {
        .addr = (uintptr_t)sync, .op = DRM_XE_UFENCE_WAIT_OP_EQ,
        .value = uf.timeline_value, .mask = ~0ull, .timeout = 2000000000ll,
        .exec_queue_id = q.exec_queue_id,
    };
    for (unsigned draw = 0; draw < test->draws; draw++) {
        if (draw) {
            // The previous fence retires all reads of these fixed-address uniforms.
            test->uniforms(mem, draw);
            cpu_clflush_range(mem + (NM_BUFFER_VA(0)-BASE), 8192);
            uf.timeline_value++;
            wait.value = uf.timeline_value;
            sync[1] = 0;
            cpu_clflush_range(sync, 64);
        }
        if (!counters_unchanged()) goto done;
        if (xe_ioctl(DRM_IOCTL_XE_EXEC, &ex)) { perror("EXEC"); goto done; }
        int rc = xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE, &wait);
        if (rc) perror("WAIT_USER_FENCE");
        cpu_clflush_range(sync, 64);
        printf("draw=%u user_fence=0x%llx postsync=0x%llx\n", draw, sync[0], sync[1]);
        if (!counters_unchanged()) goto done;
        if (rc || sync[0] != uf.timeline_value || sync[1] != POST) goto done;
    }
    {
        if (io && IOSurfaceLock(io, kIOSurfaceLockReadOnly, NULL)) goto done;
        cpu_clflush_range(pixels, RT_BYTES);
        if ((!io || pixels == IOSurfaceGetBaseAddress(io)) && test->verify(pixels, textured, tiled))
            status = 0;
        if (io && IOSurfaceUnlock(io, kIOSurfaceLockReadOnly, NULL)) status = 1;
    }
done:
    if (q.exec_queue_id) {
        struct drm_xe_exec_queue_destroy destroy = {.exec_queue_id = q.exec_queue_id};
        if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &destroy)) status = 1;
    }
    if (imported && xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0,
                                  BASE + RT, RT_BYTES)) status = 1;
    if (bound && xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, BASE, bo_size)) status = 1;
    xe_bo_unmap(bo, mem);
    xe_bo_close(bo);
    if (vm.vm_id) {
        struct drm_xe_vm_destroy destroy = {.vm_id = vm.vm_id};
        if (xe_ioctl(DRM_IOCTL_XE_VM_DESTROY, &destroy)) status = 1;
    }
    IOServiceClose(g_conn);
    if (io) CFRelease(io);
    image_audit_t images = audit_loaded_images();
    printf("dyld zero_vulkan=%d zero_libLLVM=%d zero_nvmtl=%d zero_spirv=%d\n",
           !images.vulkan, !images.llvm, !images.nvmtl, !images.spirv);
    return status || !audit_passed(images);
}

static int run_scene(const char *path, bool textured, bool offline, const scene *test) {
    nm_render_program p;
    if (!compile_library(path, textured, test->uniforms != NULL, &p)) return 1;
    printf("VS %uB vertex_id=%d urb_read=%u grf_start=%u urb=%ux%u@%u threads=%u\n",
           p.vs.base.base.program_size, p.vs.uses_vertexid, p.vs.base.urb_read_length,
           p.vs.base.base.dispatch_grf_start_reg, p.urb.entries[0], p.urb.size[0],
           p.urb.start[0], p.vs_threads);
    printf("FS %uB SIMD8/16/32=%d/%d/%d offsets=0/%u/%u grf_start=%u/%u/%u flat=%x bary=%x kill=%d\n",
           p.fs.base.program_size, p.fs.dispatch_8, p.fs.dispatch_16, p.fs.dispatch_32,
           p.fs.prog_offset_16, p.fs.prog_offset_32, p.fs.base.dispatch_grf_start_reg,
           p.fs.dispatch_grf_start_reg_16, p.fs.dispatch_grf_start_reg_32,
           p.fs.flat_inputs, p.fs.barycentric_interp_modes, p.fs.uses_kill);
    printf("FS source depth=%d w=%d varying_inputs=%u\n",
           p.fs.uses_src_depth, p.fs.uses_src_w, p.fs.num_varying_inputs);
    int status = 1;
    uint8_t *image = calloc(1, BYTES);
    if (!image || !p.vs.uses_vertexid || !p.vs.base.urb_read_length ||
        !p.vs.base.base.program_size || p.vs.base.base.program_size > 4096 ||
        p.fs.base.program_size > 4096 || !p.fs.dispatch_16 ||
        p.fs.prog_offset_16 >= p.fs.base.program_size || p.fs.prog_offset_16 % 64 ||
        p.sampled != textured || p.fs.num_varying_inputs != (textured ? 2u : 0u) ||
        p.vs.base.base.total_scratch || p.fs.base.total_scratch) {
        fprintf(stderr, "Unsupported shader payload\n");
        goto done;
    }
    memcpy(image + VS_OFFSET, p.vs_code, p.vs.base.base.program_size);
    memcpy(image + FS_OFFSET, p.fs_code, p.fs.base.program_size);
    if (textured) {
        // SBE reads one pair of vec4s after the header/position. Without
        // swizzling, VUE order must exactly match the FS attribute indices.
        for (int i = 0; i < 2; i++) {
            int slot = p.vs.base.vue_map.varying_to_slot[VARYING_SLOT_VAR0 + i];
            int attr = p.fs.urb_setup[VARYING_SLOT_VAR0 + i];
            printf("varying %d VUE=%d FS=%d\n", i, slot, attr);
            if (slot != 2 + i || attr != i || p.fs.flat_inputs || !p.fs.barycentric_interp_modes)
                goto done;
        }
        for (unsigned y = 0; y < TEX_SIDE; y++)
            for (unsigned x = 0; x < TEX_SIDE; x++)
                ((uint32_t *)(image + TEX))[y * TEX_SIDE + x] = test->texel(x, y);
    }
    if (test->uniforms) test->uniforms(image, 0);
    for (unsigned target = 0; target < (textured ? 2u : 1u); target++) {
        bool tiled = target == 1;
        if (!textured || (tiled && !test->uniforms)) {
            for (unsigned i = RT; i < BYTES; i += 4)
                *(uint32_t *)(image + i) = textured ? test->background(tiled) : SENTINEL;
        }
        size_t bytes = build_batch(image, &p, tiled);
        printf("gen125 batch=%zuB push=%uKiB PS threads=%u\n", bytes, p.push_kb, p.ps_threads);
        fflush(stdout);
        if (!bytes || bytes > VS_OFFSET) { status = 1; break; }
        status = offline ? 0 : submit(image, textured, tiled, test);
        if (status) break;
    }
done:
    free(image);
    nm_render_dispose(&p);
    return status;
}
