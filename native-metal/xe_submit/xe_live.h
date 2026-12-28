// SPDX-License-Identifier: MIT
#pragma once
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

static inline double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static io_connect_t g_conn = IO_OBJECT_NULL;

static inline int xe_ioctl(unsigned long req, void *arg) {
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

static inline uint32_t xe_bo_create(uint64_t size) {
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

static inline void *xe_bo_map(uint32_t handle, uint64_t size) {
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

static inline void xe_bo_unmap(uint32_t handle, void *ptr) {
    if (!ptr) return;
    struct drm_xe_gem_mmap_offset m;
    memset(&m, 0, sizeof(m));
    m.handle = handle;
    if (xe_ioctl(DRM_IOCTL_XE_GEM_MMAP_OFFSET, &m) == 0) {
        IOConnectUnmapMemory64(g_conn, (uint32_t)(m.offset >> 12),
                               mach_task_self(), (mach_vm_address_t)(uintptr_t)ptr);
    }
}

static inline void xe_bo_close(uint32_t handle) {
    if (!handle) return;
    struct drm_gem_close c;
    memset(&c, 0, sizeof(c));
    c.handle = handle;
    xe_ioctl(DRM_IOCTL_GEM_CLOSE, &c);
}

static inline int xe_vm_bind_bo(uint32_t vm_id, uint32_t op, uint32_t handle,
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

static inline void cpu_clflush_range(const volatile void *p, size_t len) {
    const char *cp = (const char *)p;
    for (size_t o = 0; o < len; o += 64) {
        _mm_clflush(cp + o);
    }
    _mm_mfence();
}
