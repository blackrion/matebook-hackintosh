// SPDX-License-Identifier: BSD-2-Clause-Patent
// Per-display CAWindowServerDisplay -nextWakeupTime pacing hook for WindowServer.
// Uses nvmtl_free_wakeup.h so each display keeps its own update timestamps and
// refresh period (from -minimumFrameTime, which works on macOS 26/27 where
// -maximumRefreshRate can be stubbed).
//
// Controls:
//   NVMTL_FREE_WAKEUP=0 / 1        explicit per-process override
//   boot-arg ca-free-wakeup=0 / 1  boot-level override
//   /Library/GPUBundles/NVMTLDriver.nofreewakeup  live kill-switch (rechecked every 1 s)
#include "nvmtl_free_wakeup.h"
#include <mach-o/dyld.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define NVMTL_FREE_WAKEUP_MARKER "nvmtlAppliesPerDisplayFreeWakeup"
#define NVMTL_FREE_WAKEUP_KILLFILE "/Library/GPUBundles/NVMTLDriver.nofreewakeup"

static nvmtl_wake_table gNVWakeDisplays;
static _Atomic bool gNVWakeInstalled;
static _Atomic bool gNVWakeOff;
static _Atomic double gNVWakeOffSampled;
static double (*gNVWakeOrigNext)(id, SEL);
static void (*gNVWakeOrigBegin)(id, SEL, void *, bool);
static SEL gNVWakeSelNext, gNVWakeSelRate, gNVWakeSelBegin, gNVWakeSelDisplayId;
static bool gNVWakeHasDisplayId;

static double nvmtl_wake_now(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9;
}

static double nvmtl_wake_ticks_per_sec(void) {
    static mach_timebase_info_data_t tb;
    if (!tb.denom) (void)mach_timebase_info(&tb);
    return tb.numer ? 1e9 * (double)tb.denom / (double)tb.numer : 0.0;
}

static void nvmtl_wake_marker(id self, SEL cmd) { (void)self; (void)cmd; }

static void nvmtl_wake_begin_hook(id self, SEL cmd, void *update, bool software) {
    nvmtl_wake_display *slot = nvmtl_wake_table_find(&gNVWakeDisplays, (__bridge const void *)self, NVMTL_WAKE_MAX_DISPLAYS);
    if (slot) {
        const double asked = atomic_load_explicit(&slot->asked, memory_order_relaxed);
        atomic_store_explicit(&slot->began, nvmtl_wake_start_of(nvmtl_wake_now(), asked), memory_order_relaxed);
    }
    gNVWakeOrigBegin(self, cmd, update, software);
}

static double nvmtl_wake_next_hook(id self, SEL cmd) {
    const double grid = gNVWakeOrigNext(self, cmd);
    const double now = nvmtl_wake_now();
    nvmtl_wake_display *slot = nvmtl_wake_table_find(&gNVWakeDisplays, (__bridge const void *)self, NVMTL_WAKE_MAX_DISPLAYS);
    if (!slot) return grid;
    atomic_store_explicit(&slot->asked, now, memory_order_relaxed);

    const double off_sampled = atomic_load_explicit(&gNVWakeOffSampled, memory_order_relaxed);
    if (now - off_sampled > 1.0) {
        atomic_store_explicit(&gNVWakeOffSampled, now, memory_order_relaxed);
        atomic_store_explicit(&gNVWakeOff, access(NVMTL_FREE_WAKEUP_KILLFILE, F_OK) == 0, memory_order_relaxed);
    }

    const double sampled = atomic_load_explicit(&slot->sampled, memory_order_relaxed);
    if (now - sampled > 0.5) {
        atomic_store_explicit(&slot->sampled, now, memory_order_relaxed);
        const uint64_t frame = ((uint64_t (*)(id, SEL))objc_msgSend)(self, gNVWakeSelRate);
        const double refresh = nvmtl_wake_refresh_of(frame, nvmtl_wake_ticks_per_sec());
        if (atomic_exchange_explicit(&slot->frame, frame, memory_order_relaxed) != frame) {
            const unsigned did = gNVWakeHasDisplayId ? ((unsigned (*)(id, SEL))objc_msgSend)(self, gNVWakeSelDisplayId) : 0u;
            nvlog("ca-free-wakeup: display %u minimumFrameTime %llu -> refresh %.3f ms (%.2f Hz)",
                  did, (unsigned long long)frame, refresh * 1e3, refresh > 0.0 ? 1.0 / refresh : 0.0);
        }
        atomic_store_explicit(&slot->refresh, refresh, memory_order_relaxed);
    }

    if (atomic_load_explicit(&gNVWakeOff, memory_order_relaxed)) return grid;
    return nvmtl_wake_next(grid, now,
                           atomic_load_explicit(&slot->began, memory_order_relaxed),
                           atomic_load_explicit(&slot->refresh, memory_order_relaxed));
}

static void nvmtl_free_wakeup_install(void) {
    if (atomic_load_explicit(&gNVWakeInstalled, memory_order_acquire)) return;
    Class display = objc_getClass("CAWindowServerDisplay");
    if (!display) return;

    gNVWakeSelNext = sel_registerName("nextWakeupTime");
    gNVWakeSelRate = sel_registerName("minimumFrameTime");
    gNVWakeSelBegin = sel_registerName("beginExternalUpdate:usingSoftwareRenderer:");
    gNVWakeSelDisplayId = sel_registerName("displayId");

    Method wake = class_getInstanceMethod(display, gNVWakeSelNext);
    Method rate = class_getInstanceMethod(display, gNVWakeSelRate);
    Method begin = class_getInstanceMethod(display, gNVWakeSelBegin);
    Method did = class_getInstanceMethod(display, gNVWakeSelDisplayId);
    const char *wakeType = wake ? method_getTypeEncoding(wake) : NULL;
    const char *rateType = rate ? method_getTypeEncoding(rate) : NULL;
    const char *beginType = begin ? method_getTypeEncoding(begin) : NULL;
    const char *didType = did ? method_getTypeEncoding(did) : NULL;

    if (!wakeType || wakeType[0] != 'd' || !rateType || rateType[0] != 'Q' ||
        !beginType || beginType[0] != 'v' || method_getNumberOfArguments(begin) != 4) {
        if (!atomic_exchange_explicit(&gNVWakeInstalled, true, memory_order_acq_rel))
            nvlog("ca-free-wakeup: skipped (CAWindowServerDisplay signature changed: wake=%s rate=%s begin=%s)",
                  wakeType ?: "none", rateType ?: "none", beginType ?: "none");
        return;
    }

    if (atomic_exchange_explicit(&gNVWakeInstalled, true, memory_order_acq_rel)) return;
    if (!class_addMethod(display, sel_registerName(NVMTL_FREE_WAKEUP_MARKER), (IMP)nvmtl_wake_marker, "v@:")) {
        nvlog("ca-free-wakeup: already installed by another image");
        return;
    }

    nvmtl_wake_table_init(&gNVWakeDisplays);
    gNVWakeHasDisplayId = didType && (didType[0] == 'I' || didType[0] == 'i');
    gNVWakeOrigBegin = (void (*)(id, SEL, void *, bool))method_setImplementation(begin, (IMP)nvmtl_wake_begin_hook);
    gNVWakeOrigNext = (double (*)(id, SEL))method_setImplementation(wake, (IMP)nvmtl_wake_next_hook);
    nvlog("ca-free-wakeup: ON (per-display nextWakeupTime via minimumFrameTime; kill-switch %s)", NVMTL_FREE_WAKEUP_KILLFILE);
}

static void nvmtl_free_wakeup_image_added(const struct mach_header *header, intptr_t slide) {
    (void)header; (void)slide;
    nvmtl_free_wakeup_install();
}

__attribute__((constructor)) static void nvmtl_free_wakeup_init(void) {
    const char *prog = getprogname();
    if (!prog || strcmp(prog, "WindowServer") != 0) return;

    char bootargs[1024] = {0};
    size_t blen = sizeof(bootargs) - 1;
    if (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) != 0) bootargs[0] = '\0';
    else bootargs[blen] = '\0';

    const char *env = getenv("NVMTL_FREE_WAKEUP");
    if (!nvmtl_wake_policy_enabled(env, bootargs)) {
        nvlog("ca-free-wakeup: OFF (NVMTL_FREE_WAKEUP=%s)", env ?: "unset");
        return;
    }

    nvmtl_free_wakeup_install();
    if (!atomic_load_explicit(&gNVWakeInstalled, memory_order_acquire))
        _dyld_register_func_for_add_image(nvmtl_free_wakeup_image_added);
}
