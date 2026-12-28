// SPDX-License-Identifier: MIT
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xe_drm.h"
#include "../vdbox/mi.h"

#include "transport.h"

enum { BATCH = 0x100000, IMAGE = 0x200000, OUTPUT = 0x300000 };
struct xe_device {
    io_connect_t client;
    struct drm_xe_engine_class_instance targets[3];
    bool failed;
};
struct xe_job {
    xe_device *device;
    uint32_t vm, queue;
    void *page;
    volatile uint64_t *fence;
    uint64_t done;
    bool has_vm, has_queue, submitted;
};

static bool request(io_connect_t client, uint64_t op, void *arg) {
    uint64_t args[] = {op, (uintptr_t)arg}, error = 0;
    uint32_t n = 1;
    kern_return_t kr = IOConnectCallScalarMethod(client, 0, args, 2, &error, &n);
    if (kr || n != 1 || error) {
        fprintf(stderr, "xe op=%llx kr=%x errno=%llu\n", op, kr, error);
        return false;
    }
    return true;
}

static void *query(io_connect_t client, uint32_t id, size_t minimum, size_t *size) {
    struct drm_xe_device_query q = {.query = id};
    if (!request(client, DRM_IOCTL_XE_DEVICE_QUERY, &q) || q.size < minimum || q.size > 65536) return NULL;
    *size = q.size;
    void *data = calloc(1, q.size);
    if (!data) return NULL;
    q.data = (uintptr_t)data;
    if (!request(client, DRM_IOCTL_XE_DEVICE_QUERY, &q) || *size != q.size) { free(data); return NULL; }
    return data;
}

void xe_close(xe_device *d) {
    if (d->client) IOServiceClose(d->client);
    free(d);
}

xe_device *xe_open(void) {
    xe_device *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXe"));
    io_registry_entry_t pci = 0;
    if (service && !IORegistryEntryGetParentEntry(service, kIOServicePlane, &pci)) {
        CFDataRef vendor = IORegistryEntryCreateCFProperty(pci, CFSTR("vendor-id"), NULL, 0);
        if (vendor && CFGetTypeID(vendor) == CFDataGetTypeID() && CFDataGetLength(vendor) >= 2 &&
            !memcmp(CFDataGetBytePtr(vendor), "\x86\x80", 2))
            IOServiceOpen(service, mach_task_self(), 0, &d->client);
        if (vendor) CFRelease(vendor);
        IOObjectRelease(pci);
    }
    if (service) IOObjectRelease(service);
    if (!d->client) goto fail;
    size_t size;
    struct drm_xe_query_config *cfg = query(d->client, DRM_XE_DEVICE_QUERY_CONFIG,
        sizeof(*cfg) + 8 * (DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID + 1), &size);
    if (!cfg) goto fail;
    bool valid = cfg->num_params > DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID &&
        (cfg->info[DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID] & 65535) == 0x7d55;
    free(cfg);
    if (!valid) goto fail;
    struct drm_xe_query_engines *eng = query(d->client, DRM_XE_DEVICE_QUERY_ENGINES, sizeof(*eng), &size);
    if (!eng) goto fail;
    if (eng->num_engines > (size - sizeof(*eng)) / sizeof(eng->engines[0])) {
        free(eng);
        goto fail;
    }
    for (unsigned i = 0; i < eng->num_engines; i++) {
        struct drm_xe_engine_class_instance e = eng->engines[i].instance;
        if (e.gt_id != 1) continue;
        if (e.engine_instance == 1 && e.engine_class == DRM_XE_ENGINE_CLASS_VIDEO_DECODE)
            d->targets[2] = e;
        if (e.engine_instance) continue;
        if (e.engine_class == DRM_XE_ENGINE_CLASS_VIDEO_DECODE) d->targets[0] = e;
        if (e.engine_class == DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE) d->targets[1] = e;
    }
    free(eng);
    if (d->targets[0].gt_id && d->targets[1].gt_id && d->targets[2].gt_id) return d;
fail:
    xe_close(d);
    return NULL;
}

static bool bind_pages(io_connect_t client, uint32_t vm, void *cpu, uint64_t gpu, size_t bytes) {
    if (!cpu || ((uintptr_t)cpu & 4095)) return false;
    struct drm_xe_vm_bind b = {.vm_id = vm, .num_binds = 1};
    b.bind.op = DRM_XE_VM_BIND_OP_MAP_USERPTR;
    b.bind.userptr = (uintptr_t)cpu;
    b.bind.range = bytes;
    b.bind.addr = gpu;
    b.bind.pat_index = 3;
    return request(client, DRM_IOCTL_XE_VM_BIND, &b);
}

#ifndef XE_C2_BIND_ONLY
xe_job *xe_prepare(xe_device *d, unsigned index, uint32_t signature, IOSurfaceRef s, void *output) {
    if (index > 2 || (output && index) || d->failed) return NULL;
    xe_job *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    j->device = d;
    io_connect_t client = d->client;
    struct drm_xe_engine_class_instance e = d->targets[index];
    struct drm_xe_vm_create vm = {0};
    if (!request(client, DRM_IOCTL_XE_VM_CREATE, &vm)) goto fail;
    j->vm = vm.vm_id;
    j->has_vm = true;
    struct drm_xe_exec_queue_create q = {.vm_id = vm.vm_id, .width = 1,
        .num_placements = 1, .instances = (uintptr_t)&e};
    if (!request(client, DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q)) goto fail;
    j->queue = q.exec_queue_id;
    j->has_queue = true;
    void *base = IOSurfaceGetBaseAddress(s);
    if (posix_memalign(&j->page, 4096, 4096)) goto fail;
    void *page = j->page;
    memset(page, 0, 4096);
    const uint32_t y = 0x24365870u + index + signature;
    const uint64_t uv = 0x9182736455463728ull + index + signature;
    const uint64_t done = 0x7d55000012345678ull + index + signature;
    j->done = done;
    j->fence = (volatile uint64_t *)((char *)page + 128);
    // Encode replay maps input pages but targets only a separate raw page.
    // No caller-provided commands or addresses enter the executable batch.
    uint64_t store = output ? OUTPUT : IMAGE;
    uint64_t post = OUTPUT + 8;
    if (!output) {
        if (IOSurfaceGetPlaneCount(s) != 2) goto fail;
        uintptr_t uv_base = (uintptr_t)IOSurfaceGetBaseAddressOfPlane(s, 1);
        size_t offset = uv_base - (uintptr_t)base;
        size_t bytes = IOSurfaceGetAllocSize(s);
        if (offset < 4 || bytes < 12 || offset > bytes - 8 || (bytes & 4095)) goto fail;
        post = IMAGE + offset;
    }
    if (!media_batch(page, store, post, y, uv) ||
        (output && !bind_pages(client, vm.vm_id, output, OUTPUT, 4096)) ||
        !bind_pages(client, vm.vm_id, page, BATCH, 4096) ||
        !bind_pages(client, vm.vm_id, base, IMAGE, IOSurfaceGetAllocSize(s))) goto fail;
    return j;
fail:
    xe_finish(j);
    return NULL;
}

bool xe_enqueue(xe_job *j) {
    if (!j || j->submitted || j->device->failed) return false;
    struct drm_xe_sync sync = {.type = DRM_XE_SYNC_TYPE_USER_FENCE,
        .flags = DRM_XE_SYNC_FLAG_SIGNAL, .addr = BATCH + 128, .timeline_value = j->done};
    struct drm_xe_exec x = {.exec_queue_id = j->queue, .num_syncs = 1,
        .syncs = (uintptr_t)&sync, .address = BATCH, .num_batch_buffer = 1};
    j->submitted = request(j->device->client, DRM_IOCTL_XE_EXEC, &x);
    return j->submitted;
}

xe_job *xe_submit(xe_device *d, unsigned index, uint32_t signature, IOSurfaceRef s, void *output) {
    xe_job *j = xe_prepare(d, index, signature, s, output);
    if (j && !xe_enqueue(j)) {
        xe_finish(j);
        return NULL;
    }
    return j;
}

unsigned xe_poll(xe_job *j, bool wait) {
    if (!wait) return *j->fence == j->done ? 1 : 2;
    struct drm_xe_wait_user_fence w = {.addr = (uintptr_t)j->fence,
        .op = DRM_XE_UFENCE_WAIT_OP_EQ, .value = j->done, .mask = UINT64_MAX,
        .timeout = 2000000000, .exec_queue_id = j->queue};
    if (!request(j->device->client, DRM_IOCTL_XE_WAIT_USER_FENCE, &w) ||
        *j->fence != j->done) {
        j->device->failed = true;
        return 3;
    }
    j->submitted = false;
    return 1;
}

bool xe_finish(xe_job *j) {
    if (j->submitted && !j->device->failed) xe_poll(j, true);
    io_connect_t client = j->device->client;
    struct drm_xe_exec_queue_destroy dq = {.exec_queue_id = j->queue};
    struct drm_xe_vm_destroy dv = {.vm_id = j->vm};
    if (j->has_queue && !request(client, DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &dq)) j->device->failed = true;
    if (j->has_vm && !request(client, DRM_IOCTL_XE_VM_DESTROY, &dv)) j->device->failed = true;
    // One outstanding job per live driver. Retire a failed connection before
    // dropping either USERPTR allocation. Never submit again after a timeout.
    if (j->device->failed) {
        IOServiceClose(client);
        j->device->client = IO_OBJECT_NULL;
    }
    free(j->page);
    bool ok = !j->device->failed;
    free(j);
    return ok;
}

#else
#include "c2.h"

bool c2_bind(const struct c2_region *r, size_t count) {
    xe_device *d = xe_open();
    if (!d) return false;
    struct drm_xe_vm_create vm = {0};
    bool ok = request(d->client, DRM_IOCTL_XE_VM_CREATE, &vm);
    if (ok) {
        struct drm_xe_exec_queue_create q = {.vm_id = vm.vm_id, .width = 1,
            .num_placements = 1, .instances = (uintptr_t)&d->targets[0]};
        ok = request(d->client, DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q);
        if (ok) {
            for (size_t i = 0; i < count; ++i) {
                if (!bind_pages(d->client, vm.vm_id, r[i].cpu, r[i].va, r[i].bytes)) {
                    ok = false;
                    break;
                }
                printf("GT1 VCS0 PAT3 %-10s %#llx +%zu\n", r[i].name, r[i].va, r[i].bytes);
            }
            struct drm_xe_exec_queue_destroy dq = {.exec_queue_id = q.exec_queue_id};
            if (!request(d->client, DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &dq)) ok = false;
        }
        struct drm_xe_vm_destroy dv = {.vm_id = vm.vm_id};
        if (!request(d->client, DRM_IOCTL_XE_VM_DESTROY, &dv)) ok = false;
    }
    xe_close(d);
    return ok;
}
#endif
