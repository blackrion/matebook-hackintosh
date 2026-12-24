// SPDX-License-Identifier: MIT
// Pure policy for CoreGraphics / QuartzCore IOSurface CPU mapping sync in
// -[NVMTLCommandBuffer waitUntilScheduled].
//
// Background (adapted for IntelXe/NMXAccel from Snapdragon-Hackintosh 2c65cff):
// QuartzCore's accelerated CG contexts render into an IOSurface, commit, and
// call -waitUntilScheduled; ImageIO then calls IOSurfaceLock and reads the
// pixels on the CPU.
//
// In NVMTLDriver + NMXAccel:
//  - Unfolded private writes already set _scheduleAfterPublish = YES.
//  - Adopted _vramOn / shared_surface writes mark IOSurfaceDeviceCache dirty
//    at submission before nvmtlMarkScheduled, so IOSurfaceLock pages off after
//    waiting for the GPU fence without stalling 120 Hz GPU-only app pipelines.
//  - However, folded non-vramOn, non-demoted surfaces (e.g. 16-bit RGBA16Unorm
//    or multi-plane surfaces not adopted by NMXAccel's surfvram) and any vpub
//    surface whose IOSurfaceDeviceCache dirty mark failed have NO kernel
//    IOSurfaceDeviceCache wait on IOSurfaceLock, yet nvmtl_part_published_at_submit
//    marks them scheduled at submission. Upgrading -waitUntilScheduled to
//    -waitUntilCompleted solely for QuartzCore.framework callers on those
//    unprotected surface writes prevents torn CPU reads with zero 120 Hz stall
//    on WindowServer or adopted _vramOn app pipelines.
#ifndef NVMTL_CG_SURFACE_WAIT_H
#define NVMTL_CG_SURFACE_WAIT_H

#include <stdbool.h>
#include <string.h>

static inline bool nvmtl_cg_surface_wait_enabled(const char *env_val, bool is_window_server) {
    if (is_window_server) return false;
    if (env_val && env_val[0] == '0') return false;
    return true;
}

static inline bool nvmtl_cg_surface_wait_caller_path(const char *dli_fname) {
    return dli_fname != NULL && strstr(dli_fname, "/QuartzCore.framework/") != NULL;
}

static inline bool nvmtl_cg_surface_needs_wait(bool unprotected_surface_write,
                                               bool is_window_server,
                                               bool caller_is_quartzcore,
                                               const char *env_val) {
    return unprotected_surface_write &&
           nvmtl_cg_surface_wait_enabled(env_val, is_window_server) &&
           caller_is_quartzcore;
}

#endif /* NVMTL_CG_SURFACE_WAIT_H */
