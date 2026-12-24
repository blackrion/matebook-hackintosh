// SPDX-License-Identifier: MIT
// Opt-in IOSurfaces only. The control port owns a view, never a GPU VM. The
// installed ANV still owns VM_BIND, syncobj import and the actual EXEC fence.
#include <IOKit/IOKitLib.h>
#include "../../kernel/IntelXe/uapi/drm.h"
#include "../../kernel/IntelXe/uapi/intelxe_surface_v3.h"
typedef struct NVHostView {
    struct NVHostView *next;
    struct drm_intelxe_surface_v3 q;
    io_connect_t port;
    nvmtl_lease_hold *owner;
    int retired;
} NVHostView;
static pthread_mutex_t nvhost_mutex = PTHREAD_MUTEX_INITIALIZER;
static NVHostView *nvhost_views;
static _Atomic unsigned nvhost_count;
static int nvhost_ioctl(io_connect_t port, uint32_t req, void *arg) {
    uint64_t in[2] = {req, (uintptr_t)arg}, out = 0;
    uint32_t n = 1;
    return IOConnectCallScalarMethod(port, 0, in, 2, &out, &n) == KERN_SUCCESS && n == 1 ? (int)out : EIO;
}
static int nvhost_op(NVHostView *v, unsigned op) {
    struct drm_intelxe_surface_v3 q = v->q;
    q.op = op;
    int err = nvhost_ioctl(v->port, DRM_IOCTL_INTELXE_SURFACE_V3, &q);
    if (!err) v->q = q;
    return err;
}
static void nvhost_free(NVHostView *v) {
    if (v->q.handle) (void)nvhost_op(v, XE_V3_RELEASE);
    if (v->port) IOServiceClose(v->port);
    free(v);
}
static void nvhost_unlink(NVHostView **p) {
    NVHostView *v = *p;
    *p = v->next;
    atomic_fetch_sub(&nvhost_count, 1);
    nvhost_free(v);
}
static void nvhost_release(NVHostView *v) {
    pthread_mutex_lock(&nvhost_mutex);
    for (NVHostView **p = &nvhost_views; *p; p = &(*p)->next) if (*p == v) {
        if (v->owner) v->retired = 1;
        else nvhost_unlink(p);
        break;
    }
    pthread_mutex_unlock(&nvhost_mutex);
}
static pthread_cond_t nvhost_changed = PTHREAD_COND_INITIALIZER;
// Only successful kernel PUBLISH proves the matching EXEC retired. A worker
// may help a submitted predecessor on another queue whose finish is behind it.
static int nvhost_finish_locked(NVHostView *v) {
    int err = nvhost_op(v, v->owner->publish ? XE_V3_PUBLISH : XE_V3_ABORT);
    if (err == EBUSY && !v->owner->publish) err = nvhost_op(v, XE_V3_PUBLISH);
    if (!err) { v->owner = NULL; pthread_cond_broadcast(&nvhost_changed); }
    return err;
}
static int nvhost_retry(nvmtl_lease_hold *hold) {
    int err = 0;
    pthread_mutex_lock(&nvhost_mutex);
    for (NVHostView **p = &nvhost_views; *p;) {
        NVHostView *v = *p;
        if (v->owner == hold) {
            int rc = nvhost_finish_locked(v);
            if (rc) err = rc;
            else if (v->retired) { nvhost_unlink(p); continue; }
        }
        p = &v->next;
    }
    pthread_mutex_unlock(&nvhost_mutex);
    return err;
}
static void nvhost_submitted(nvmtl_lease_hold *hold) {
    if (!hold) return;
    pthread_mutex_lock(&nvhost_mutex);
    hold->publish = 1;
    pthread_mutex_unlock(&nvhost_mutex);
}
static int nvhost_complete(nvmtl_lease_hold *hold, int publish) {
    if (!hold) return 0;
    if (publish) nvhost_submitted(hold);
    return nvmtl_lease_retire(hold);
}
// Acquire the entire set before issuing even one IMPORT. No partial set is
// held across a wait, including when two processes visit SIDs in reverse order.
static int nvhost_acquire(nvk_cmdbuf *c, nvmtl_lease_hold **hold) {
    if (!c->isync.n || !atomic_load(&nvhost_count)) return 0;
    const uint32_t *sids = nvmtl_isync_sids(&c->isync);
    const uint8_t *writes = nvmtl_isync_writes(&c->isync);
    int err = 0;
    pthread_mutex_lock(&nvhost_mutex);
    for (unsigned i = 0; !err && i < c->isync.n; ++i) {
        NVHostView *target = NULL;
        for (NVHostView **p = &nvhost_views; *p;) {
            NVHostView *v = *p;
            if (v->q.sid == sids[i]) {
                if (v->owner && v->owner != *hold && (!v->owner->publish || nvhost_finish_locked(v))) {
                    err = EBUSY; break;
                }
                if (v->retired && !v->owner) { nvhost_unlink(p); continue; }
                if (!v->retired && !target) target = v;
            }
            p = &v->next;
        }
        if (err || !target) continue;
        if (!*hold) {
            *hold = calloc(1, sizeof **hold);
            if (!*hold) { err = ENOMEM; break; }
            (*hold)->finish = nvhost_retry;
        }
        err = nvhost_op(target, writes[i] ? XE_V3_ACQUIRE_WRITE : XE_V3_ACQUIRE_READ);
        if (!err) { target->owner = *hold; c->shared_sync = 1; }
    }
    pthread_mutex_unlock(&nvhost_mutex);
    if (err) { nvhost_complete(*hold, 0); *hold = NULL; }
    return err;
}
// Ahead callers never sleep under the combiner/class lock. The worker and
// direct submits back off outside the queue mutex, also covering peer ports.
static int nvhost_reserve(nvk_cmdbuf *c, nvmtl_lease_hold **hold, int ahead) {
    int err = nvhost_acquire(c, hold);
    if (err != EBUSY || ahead) return err;
    const uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    const uint64_t budget = (uint64_t)nvmtl_gpu_wait_budget_ms() * 10000000ull;
    for (long ns = 50000; err == EBUSY && g_state == 1; ns = ns < 2000000 ? ns * 2 : ns) {
        if (clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start >= budget) return ETIMEDOUT;
        const struct timespec pause = {0, ns};
        pthread_mutex_lock(&nvhost_mutex);
        pthread_cond_timedwait_relative_np(&nvhost_changed, &nvhost_mutex, &pause);
        pthread_mutex_unlock(&nvhost_mutex);
        err = nvhost_acquire(c, hold);
    }
    return err;
}
// Returns 0 for legacy admission, 1 for HOST, -1 for a conflicting authority.
int nvmtl_host_image(uint32_t sid, void *base, size_t bytes, size_t pitch, uint32_t w, uint32_t h,
                     uint32_t fmt, nvk_buffer *b, nvk_image *img) {
    if (!g_integrated || !g_host_import || !g_host_align || !nvmtl_vk_isync() || !base || !bytes ||
        (uintptr_t)base % g_host_align || bytes % g_host_align || pitch > UINT32_MAX || !pitch ||
        w > pitch / 4 || h > bytes / pitch || (pitch & 3) || (bytes & 4095)) return 0;
    NVHostView *v = calloc(1, sizeof(*v));
    if (!v) return -1;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
    if (svc) { IOServiceOpen(svc, mach_task_self(), 0x42353830u, &v->port); IOObjectRelease(svc); }
    if (!v->port) {
        svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXe"));
        if (svc) { IOServiceOpen(svc, mach_task_self(), 0, &v->port); IOObjectRelease(svc); }
    }
    struct drm_get_cap cap = {INTELXE_CAP_SURFACE_V3, 0};
    if (!v->port || nvhost_ioctl(v->port, DRM_IOCTL_GET_CAP, &cap) || cap.value != 3) { nvhost_free(v); return 0; }
    v->q = (struct drm_intelxe_surface_v3){ .version = 3, .bytes = sizeof(v->q),
        .flags = XE_V3_CONTROLLED | (fmt == VK_FORMAT_R8G8B8A8_UNORM ? XE_V3_RGBA : 0),
        .sid = sid, .layout = XE_V3_LINEAR_HOST, .size = bytes, .pitch = (uint32_t)pitch,
        .linear_pitch = (uint32_t)pitch, .width = w, .height = h, .cpp = 4, .point = (uintptr_t)base };
    int err = nvhost_op(v, XE_V3_QUERY);
    if (err) { nvhost_free(v); return err == EBUSY || err == ESTALE ? -1 : 0; }
    // Never reuse an unregistered userptr from the import cache.
    nvhost_importing = 1;
    int failed = nvmtl_vk_buffer_import_host(base, bytes, b);
    nvhost_importing = 0;
    if (!failed) {
        b->host_view = v;
        failed = nvhost_op(v, XE_V3_QUERY) || nvmtl_vk_image_create_buffer_alias(w, h, fmt, 4, 0, 1, 1, b, 0, pitch, img);
        if (failed) { b->host_view = NULL; nvmtl_vk_buffer_destroy_uncached(b); }
    }
    if (failed) { nvhost_free(v); return -1; }
    img->shared_surface = 1; img->shared_sid = sid;
    pthread_mutex_lock(&nvhost_mutex);
    v->next = nvhost_views; nvhost_views = v;
    atomic_fetch_add(&nvhost_count, 1);
    pthread_mutex_unlock(&nvhost_mutex);
    return 1;
}
