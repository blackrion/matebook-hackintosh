// SPDX-License-Identifier: MIT
#include "../compiler/air_render.h"
#include "render_batch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool compile_library(const char *path, nm_render_program *p) {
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
        const nm_metallib_fn_t *f = nm_metallib_find(&lib, i ? "tri_fs" : "tri_vs");
        ok = f && f->stage == i && nm_air_bc_decode(f->bitcode, f->bitcode_size,
                    f->name, &m[i], err, sizeof(err)) && m[i].stage == i;
        if (ok) printf("AIR %s: %u instructions\n", f->name, m[i].inst_count);
    }
    if (ok) ok = nm_compile_render(&m[0], &m[1], p);
    if (!ok) fprintf(stderr, "Graphics compilation failed: %s\n", err);
    for (unsigned i = 0; i < 2; i++) nm_air_module_dispose(&m[i]);
    nm_metallib_dispose(&lib);
    return ok;
}

static bool verify(const uint32_t *pixels) {
    unsigned inside = 0, outside = 0, bad = 0, written = 0;
    for (int y = 0; y < SIDE; y++) {
        for (int x = 0; x < SIDE; x++) {
            // Screen corners (64,160), (192,160), (64,96). Double pixel
            // centers to evaluate the diagonal with exact integer arithmetic.
            int dx = 2 * x + 1 - 128, dy = 320 - (2 * y + 1);
            bool hit = dx > 0 && dy > 0 && dx + 2 * dy < 256;
            // UNORM8 round((x + 0.5) * 255 / 256), no half-way cases.
            unsigned green = ((2 * x + 1) * 255 + 256) / 512;
            uint32_t expected = hit ? (0xffff0080u | (green << 8)) : SENTINEL;
            uint32_t got = pixels[y * SIDE + x];
            written += got != SENTINEL;
            if (got != expected) {
                if (bad++ < 5) fprintf(stderr, "(%d,%d) got=%08x expected=%08x\n",
                                       x, y, got, expected);
            } else if (hit) inside++;
            else outside++;
        }
    }
    printf("BGRA8 linear UMA: inside=%u/4096 outside=%u/61440 written=%u mismatches=%u\n",
           inside, outside, written, bad);
    return !bad && inside == 4096 && outside == 61440;
}

static int submit(const uint8_t *image) {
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
    bool bound = false;
    struct drm_xe_vm_create vm = {0};
    struct drm_xe_engine_class_instance engine = {.engine_class = DRM_XE_ENGINE_CLASS_RENDER};
    struct drm_xe_exec_queue_create q = {
        .width = 1, .num_placements = 1, .instances = (uintptr_t)&engine,
    };
    if (xe_ioctl(DRM_IOCTL_XE_VM_CREATE, &vm)) { perror("VM_CREATE"); goto done; }
    q.vm_id = vm.vm_id;
    bo = xe_bo_create(BYTES);
    if (!bo || !(mem = xe_bo_map(bo, BYTES))) goto done;
    if (xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_MAP, bo, BASE, BYTES)) {
        perror("VM_BIND"); goto done;
    }
    bound = true;
    memcpy(mem, image, BYTES);
    cpu_clflush_range(mem, BYTES);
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
    if (xe_ioctl(DRM_IOCTL_XE_EXEC, &ex)) { perror("EXEC"); goto done; }
    int rc = xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE, &wait);
    if (rc) perror("WAIT_USER_FENCE");
    cpu_clflush_range(sync, 64);
    printf("user_fence=0x%llx postsync=0x%llx\n", sync[0], sync[1]);
    if (!rc && sync[0] == uf.timeline_value && sync[1] == POST) {
        cpu_clflush_range(mem + RT, BYTES - RT);
        if (verify((const uint32_t *)(mem + RT))) status = 0;
    }
done:
    if (q.exec_queue_id) {
        struct drm_xe_exec_queue_destroy destroy = {.exec_queue_id = q.exec_queue_id};
        if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &destroy)) status = 1;
    }
    if (bound && xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, BASE, BYTES)) status = 1;
    xe_bo_unmap(bo, mem);
    xe_bo_close(bo);
    if (vm.vm_id) {
        struct drm_xe_vm_destroy destroy = {.vm_id = vm.vm_id};
        if (xe_ioctl(DRM_IOCTL_XE_VM_DESTROY, &destroy)) status = 1;
    }
    IOServiceClose(g_conn);
    image_audit_t images = audit_loaded_images();
    printf("dyld zero_vulkan=%d zero_libLLVM=%d zero_nvmtl=%d zero_spirv=%d\n",
           !images.vulkan, !images.llvm, !images.nvmtl, !images.spirv);
    return status || !audit_passed(images);
}

int main(int argc, char **argv) {
    nm_render_program p;
    if (argc != 2 && !(argc == 3 && !strcmp(argv[2], "--offline"))) {
        fprintf(stderr, "usage: %s tri.metallib [--offline]\n", argv[0]);
        return 1;
    }
    if (!compile_library(argv[1], &p)) return 1;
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
        p.fs.num_varying_inputs ||
        p.vs.base.base.total_scratch || p.fs.base.total_scratch) {
        fprintf(stderr, "Unsupported shader payload\n");
        goto done;
    }
    memcpy(image + VS_OFFSET, p.vs_code, p.vs.base.base.program_size);
    memcpy(image + FS_OFFSET, p.fs_code, p.fs.base.program_size);
    for (unsigned i = RT; i < BYTES; i += 4) *(uint32_t *)(image + i) = SENTINEL;
    size_t bytes = build_batch(image, &p);
    printf("gen125 batch=%zuB push=%uKiB PS threads=%u\n", bytes, p.push_kb, p.ps_threads);
    fflush(stdout);
    if (bytes <= VS_OFFSET)
        status = argc == 3 ? 0 : submit(image);
done:
    free(image);
    nm_render_dispose(&p);
    return status;
}
