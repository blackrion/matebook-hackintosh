// SPDX-License-Identifier: MIT
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "xe_drm.h"
#include "../vdbox/mi.h"

#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "%d: %s failed\n", __LINE__, #c); exit(1); } } while (0)
enum { BATCH = 0x100000, IMAGE = 0x200000, Y_SIZE = 4096, SIZE = 8192 };
static io_connect_t client;

static void request(uint64_t op, void *arg) {
    uint64_t args[] = {op, (uintptr_t)arg}, error = 0;
    uint32_t n = 1;
    kern_return_t kr = IOConnectCallScalarMethod(client, 0, args, 2, &error, &n);
    if (kr || n != 1 || error) {
        fprintf(stderr, "xe op=%llx kr=%x errno=%llu\n", op, kr, error);
        exit(1);
    }
}

static void *query(uint32_t id, size_t minimum, size_t *size) {
    struct drm_xe_device_query q = {.query = id};
    request(DRM_IOCTL_XE_DEVICE_QUERY, &q);
    REQUIRE(q.size >= minimum && q.size <= 65536);
    *size = q.size;
    void *data = calloc(1, q.size);
    REQUIRE(data);
    q.data = (uintptr_t)data;
    request(DRM_IOCTL_XE_DEVICE_QUERY, &q);
    REQUIRE(*size == q.size);
    return data;
}

static void number(CFMutableDictionaryRef d, CFStringRef key, int value) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    REQUIRE(n);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

static CFMutableDictionaryRef dictionary(void) {
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    REQUIRE(d);
    return d;
}

static IOSurfaceRef nv12(void) {
    CFMutableDictionaryRef d = dictionary();
    number(d, kIOSurfaceWidth, 64);
    number(d, kIOSurfaceHeight, 64);
    number(d, kIOSurfacePixelFormat, 0x34323076); // 420v
    number(d, kIOSurfaceAllocSize, SIZE);
    CFMutableArrayRef planes = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
    REQUIRE(planes);
    for (int i = 0; i < 2; i++) {
        CFMutableDictionaryRef p = dictionary();
        number(p, kIOSurfacePlaneWidth, 64 >> i);
        number(p, kIOSurfacePlaneHeight, 64 >> i);
        number(p, kIOSurfacePlaneBytesPerElement, 1 << i);
        number(p, kIOSurfacePlaneBytesPerRow, 64);
        number(p, kIOSurfacePlaneOffset, i * Y_SIZE);
        number(p, kIOSurfacePlaneSize, Y_SIZE >> i);
        CFArrayAppendValue(planes, p);
        CFRelease(p);
    }
    CFDictionarySetValue(d, kIOSurfacePlaneInfo, planes);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(planes);
    CFRelease(d);
    REQUIRE(s && IOSurfaceGetPlaneCount(s) == 2 && IOSurfaceGetAllocSize(s) == SIZE);
    REQUIRE(IOSurfaceGetPixelFormat(s) == 0x34323076);
    return s;
}

static void bind_pages(uint32_t vm, void *cpu, uint64_t gpu, size_t bytes) {
    REQUIRE(cpu && !((uintptr_t)cpu & 4095));
    struct drm_xe_vm_bind b = {.vm_id = vm, .num_binds = 1};
    b.bind.op = DRM_XE_VM_BIND_OP_MAP_USERPTR;
    b.bind.userptr = (uintptr_t)cpu;
    b.bind.range = bytes;
    b.bind.addr = gpu;
    b.bind.pat_index = 3;
    request(DRM_IOCTL_XE_VM_BIND, &b);
}

static void run(struct drm_xe_engine_class_instance e, unsigned index) {
    struct drm_xe_vm_create vm = {0};
    request(DRM_IOCTL_XE_VM_CREATE, &vm);
    struct drm_xe_exec_queue_create q = {.vm_id = vm.vm_id, .width = 1,
        .num_placements = 1, .instances = (uintptr_t)&e};
    request(DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q);
    IOSurfaceRef s = nv12();
    REQUIRE(!IOSurfaceLock(s, 0, NULL));
    uint8_t *base = IOSurfaceGetBaseAddress(s);
    REQUIRE(base && IOSurfaceGetBaseAddressOfPlane(s, 0) == base &&
            IOSurfaceGetBaseAddressOfPlane(s, 1) == base + Y_SIZE);
    memset(base, 0xa5, SIZE);
    REQUIRE(!IOSurfaceUnlock(s, 0, NULL));

    void *page = NULL;
    REQUIRE(!posix_memalign(&page, 4096, 4096));
    memset(page, 0, 4096);
    const uint32_t y = 0x24365870u + index;
    const uint64_t uv = 0x9182736455463728ull + index;
    const uint64_t done = 0x7d55000012345678ull + index;
    volatile uint64_t *fence = (volatile uint64_t *)((char *)page + 128);
    REQUIRE(media_batch(page, IMAGE, IMAGE + Y_SIZE, y, uv));
    bind_pages(vm.vm_id, page, BATCH, 4096);
    bind_pages(vm.vm_id, base, IMAGE, SIZE);
    struct drm_xe_sync sync = {.type = DRM_XE_SYNC_TYPE_USER_FENCE,
        .flags = DRM_XE_SYNC_FLAG_SIGNAL, .addr = BATCH + 128, .timeline_value = done};
    struct drm_xe_exec x = {.exec_queue_id = q.exec_queue_id, .num_syncs = 1,
        .syncs = (uintptr_t)&sync, .address = BATCH, .num_batch_buffer = 1};
    struct drm_xe_wait_user_fence wait = {.addr = (uintptr_t)fence,
        .op = DRM_XE_UFENCE_WAIT_OP_EQ, .value = done, .mask = UINT64_MAX,
        .timeout = 2000000000, .exec_queue_id = q.exec_queue_id};
    uint64_t a = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    request(DRM_IOCTL_XE_EXEC, &x);
    uint64_t b = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    request(DRM_IOCTL_XE_WAIT_USER_FENCE, &wait);
    uint64_t c = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    REQUIRE(*fence == done);
    uint8_t expected[SIZE];
    memset(expected, 0xa5, SIZE);
    memcpy(expected, &y, sizeof y);
    memcpy(expected + Y_SIZE, &uv, sizeof uv);
    REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
    REQUIRE(base == IOSurfaceGetBaseAddress(s));
    for (size_t i = 0; i < SIZE; ++i) {
        if (base[i] != expected[i]) {
            fprintf(stderr, "offset=%zu got=%02x expected=%02x\n", i, base[i], expected[i]);
            exit(1);
        }
    }
    REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
    printf("%s NV12 %d/%d store=%08x post=%016llx fence=%016llx submit=%.3fus gpu_wait=%.3fus\n",
        index ? "VECS0" : "VCS0", SIZE, SIZE, y, uv, *fence, (b-a)/1e3, (c-b)/1e3);
    struct drm_xe_exec_queue_destroy dq = {.exec_queue_id = q.exec_queue_id};
    request(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &dq);
    struct drm_xe_vm_destroy dv = {.vm_id = vm.vm_id};
    request(DRM_IOCTL_XE_VM_DESTROY, &dv);
    CFRelease(s);
    free(page);
}

int main(int argc, char **argv) {
    REQUIRE(argc == 1 || (argc == 2 && !strcmp(argv[1], "--live")));
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXe"));
    REQUIRE(service);
    io_registry_entry_t pci;
    REQUIRE(!IORegistryEntryGetParentEntry(service, kIOServicePlane, &pci));
    CFDataRef vendor = IORegistryEntryCreateCFProperty(pci, CFSTR("vendor-id"), NULL, 0);
    REQUIRE(vendor && CFGetTypeID(vendor) == CFDataGetTypeID() && CFDataGetLength(vendor) >= 2 &&
            !memcmp(CFDataGetBytePtr(vendor), "\x86\x80", 2));
    CFRelease(vendor);
    IOObjectRelease(pci);
    REQUIRE(!IOServiceOpen(service, mach_task_self(), 0, &client));
    IOObjectRelease(service);
    size_t size;
    struct drm_xe_query_config *cfg = query(DRM_XE_DEVICE_QUERY_CONFIG,
        sizeof(*cfg) + 8 * (DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID + 1), &size);
    REQUIRE(cfg->num_params > DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID &&
            (cfg->info[DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID] & 65535) == 0x7d55);
    free(cfg);
    puts("8086:7D55 gt_id engine_class engine_instance");
    struct drm_xe_query_engines *eng = query(DRM_XE_DEVICE_QUERY_ENGINES, sizeof(*eng), &size);
    REQUIRE(eng->num_engines <= (size - sizeof(*eng)) / sizeof(eng->engines[0]));
    struct drm_xe_engine_class_instance targets[2] = {0};
    for (unsigned i = 0; i < eng->num_engines; i++) {
        struct drm_xe_engine_class_instance e = eng->engines[i].instance;
        printf("          %u %u %u\n", e.gt_id, e.engine_class, e.engine_instance);
        if (e.gt_id != 1 || e.engine_instance) continue;
        if (e.engine_class == DRM_XE_ENGINE_CLASS_VIDEO_DECODE) targets[0] = e;
        if (e.engine_class == DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE) targets[1] = e;
    }
    free(eng);
    REQUIRE(targets[0].gt_id && targets[1].gt_id);
    if (argc == 2) for (unsigned i = 0; i < 2; i++) run(targets[i], i);
    REQUIRE(!IOServiceClose(client));
}
