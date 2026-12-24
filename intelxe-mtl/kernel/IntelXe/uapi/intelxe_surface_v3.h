// SPDX-License-Identifier: MIT
#pragma once
#define INTELXE_CAP_SURFACE_V3 0xb5800006ull
#define DRM_INTELXE_SURFACE_V3 0x57
#define DRM_IOCTL_INTELXE_SURFACE_V3 DRM_IOWR(DRM_COMMAND_BASE + DRM_INTELXE_SURFACE_V3, struct drm_intelxe_surface_v3)
enum { XE_V3_QUERY, XE_V3_ACQUIRE_READ, XE_V3_ACQUIRE_WRITE, XE_V3_PUBLISH, XE_V3_ABORT, XE_V3_RELEASE };
enum { XE_V3_TILE4_SHARED = 1, XE_V3_LINEAR_HOST = 2 };
/* Controlled non-display participants only. QUERY opens a client-local view,
 * point supplies its page-aligned host address for MAP_USERPTR identification.
 * handle identifies this view only, never a mappable GEM name. RELEASE closes it.
 * ACQUIRE precedes SURFACE_FENCE_IMPORT on the submitting thread. PUBLISH
 * requires the EXEC completion. ABORT cancels an unsubmitted acquisition.
 * Repeating QUERY with the returned identity and handle verifies MAP_USERPTR
 * without adding a reference. A cooperating CPU client sets XE_V3_CPU on
 * ACQUIRE and the matching PUBLISH/ABORT only. CPU PUBLISH must follow all
 * page accesses. CPU leases are never valid GPU import tickets. */
#define XE_V3_CONTROLLED 1u
#define XE_V3_RGBA 2u
#define XE_V3_CPU 4u
struct drm_intelxe_surface_v3 {
    __u32 version, bytes, op, flags;
    __u32 sid, plane, handle, layout;
    __u64 instance, layout_epoch, content_epoch;
    __u64 size, modifier, lease;
    __u32 pitch, linear_pitch, width, height;
    __u32 cpp, syncobj;
    __u64 point, reserved[2];
};
#ifdef __cplusplus
static_assert(sizeof(drm_intelxe_surface_v3) == 128 && alignof(drm_intelxe_surface_v3) == 8, "surface V3 ABI");
#else
_Static_assert(sizeof(struct drm_intelxe_surface_v3) == 128 && _Alignof(struct drm_intelxe_surface_v3) == 8, "surface V3 ABI");
#endif
