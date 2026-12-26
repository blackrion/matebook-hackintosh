// SPDX-License-Identifier: BSD-2-Clause
// FLMHPlatform: give Meteor Lake P-cores their real turbo under macOS XCPM, and optionally let cores reach C8/C10.
//
// XCPM predates Intel's hybrid CPUs.  It writes IA32_HWP_REQUEST in 100 MHz ratio units, but hybrid P-cores count
// HWP performance in smaller units (80 MHz on Meteor Lake), so the 4.5 GHz turbo of a Core Ultra 5 125H P-core ends
// up at ~3.6 GHz (measured 3.37 GHz single-thread on FLMH, 2026-12-10).  This plugin routes the XCPM routine that
// writes the local CPU's request. flmhpmmerge=1 can fuse the P-core conversion with the guarded 25G342
// package-mode local write. The post hook still tracks package-only changes and verifies the final state.
//
// The idea and the XCPM site (_xcpm_enable_pstate_ctrs + 0x1190, a static routine that ends in mov ecx,0x774; wrmsr)
// come from JulioNectar's XE-PM work for Raptor Lake (Hackintosh-XPS13Plus-IrisXe-Tahoe); this is an independent
// implementation.  Unlike that profile it never uses mp_rendezvous (an all-CPU rendezvous under GuC interrupts is
// what panicked this machine with IntelSpeedShiftEPP): every MSR write happens on the CPU XCPM is already running on.
//
// Opt-in: boot-arg -flmhpm.  Options: flmhpmepp=N (0..255, energy-performance preference; default keeps XCPM's),
// flmhpmcst=0|1 (C8/C10 instead of C3 in XCPM's idle table, default 0), -flmhpmoff disables the plugin.
// Live: sysctl debug.flmhpm (on/epp writable as root for A/B without a reboot).
#include <Headers/plugin_start.hpp>
#include "cpu_guard.h"
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <kern/thread_call.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "FLMHSmcSensors.hpp"
#include "hwp_math.h"
#include "hwp_local.h"
#include "idle_attribution.h"
#include "smc_telemetry.h"
#include "kbd.h"

extern struct sysctl_oid sysctl__debug_flmhpm_smc, sysctl__debug_flmhpm_kbd;

static inline uint64_t rdmsr64(uint32_t m) { uint32_t lo, hi; asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m)); return ((uint64_t)hi << 32) | lo; }
static inline void wrmsr64(uint32_t m, uint64_t v) { asm volatile("wrmsr" : : "c"(m), "a"((uint32_t)v), "d"((uint32_t)(v >> 32))); }
extern "C" int rdmsr_carefully(uint32_t msr, uint32_t *lo, uint32_t *hi);

enum : uint32_t {
    MSR_PKG_CST_CONFIG_CONTROL = 0xE2,
    MSR_TEMPERATURE_TARGET = 0x1A2,
    MSR_TURBO_RATIO_LIMIT = 0x1AD,
    MSR_IA32_PKG_THERM_STATUS = 0x1B1,
    MSR_PKG_C3_RESIDENCY = 0x3F8,
    MSR_PKG_C6_RESIDENCY = 0x3F9,
    MSR_PKG_C7_RESIDENCY = 0x3FA,
    MSR_CORE_C6_RESIDENCY = 0x3FD,
    MSR_CORE_C7_RESIDENCY = 0x3FE,
    MSR_RAPL_POWER_UNIT = 0x606,
    MSR_PKG_C2_RESIDENCY = 0x60D,
    MSR_PKG_POWER_LIMIT = 0x610,
    MSR_PKG_C8_RESIDENCY = 0x630,
    MSR_PKG_C9_RESIDENCY = 0x631,
    MSR_PKG_C10_RESIDENCY = 0x632,
    MSR_IA32_PERF_LIMIT_REASONS = 0x64F,
    MSR_GT_PERF_LIMIT_REASONS = 0x6B0,
    MSR_PM_ENABLE = 0x770,
    MSR_HWP_CAPABILITIES = 0x771,
    MSR_HWP_REQUEST_PKG = 0x772,
    MSR_HWP_REQUEST = 0x774,
};
static constexpr uint32_t kPl1MinW = 15, kPl1MaxW = 65;

static int gOn = 0;              // debug.flmhpm.on: enabled at route installation, writable for A/B
static int gEpp = -1;            // debug.flmhpm.epp: AC EPP override 0..255, -1 keeps XCPM's
static int gEppBat = -1;         // debug.flmhpm.epp_bat: battery EPP override 0..255, -1 keeps XCPM's
static int gAcOnline = -1;       // debug.flmhpm.ac: 1=AC, 0=Battery, -1=unknown (event-driven via IOPMPowerSource)
static uint32_t gTurboMax = 0;   // debug.flmhpm.turbo_max: MSR_TURBO_RATIO_LIMIT[7:0] (1-core turbo, 45 on 125H)
static IONotifier *gPsMatchNotifier = nullptr, *gPsInterestNotifier = nullptr;
static IOLock *gPsLock = nullptr;
static IOService *gPsProvider = nullptr;
static bool gPsRegistering = false;
static int gRoute = 0;           // 1 routed; 2 symbol missing; 3 site not found; 4 route failed
static bool gMergeWant = false;
static int gMerge = 0;           // 0 stock, 1 fused, 2 unsupported, 3 layout mismatch, 4 route failed
static int gCst = 0;             // 1 C8/C10 on; 0 stock; 2 table missing; 3 unexpected hints; 4 write failed
static int gCstWant = 0;
static int gPl1Boot = 0;         // immutable after boot argument parsing
static FlmhPl1State gPl1;
static IOLock *gPl1Lock = nullptr;
static uint64_t gPowerUnitMsr = 0, gBiosPl1Msr = 0;
static bool gHasPkgTherm = false;
static uint64_t gRouteOff = 0;   // offset of the routed site from _xcpm_enable_pstate_ctrs
static int gHighestSeen = 0;     // largest HWP highest performance seen on a rescaled core
static mach_vm_address_t gOrgSetReq = 0, gCstTablePtr = 0;
// diagnostics: how often XCPM's routine runs and why a request was left alone
static bool gHasHwp = false, gHasHwpPkg = false;   // CPUID.06H:EAX bits 7 / 11 (leaf 6 is not spoofed)
static uint64_t gLastPmEnable = 0;

// CPU 0 investigation (2026-12-10: CPU 0 misses rendezvous and NMIs during stackshots).  Per logical CPU, from inside
// XCPM's own frequent routine (no IPIs): MSR_SMI_COUNT (0x34, SMIs this CPU has taken) and the longest gap between two
// calls on that CPU.  A CPU that keeps disappearing into SMM shows a fast-growing SMI count; a long gap on a busy CPU
// means it was not running kernel code for that long.  debug.flmhpm.percpu shows them, writing
// debug.flmhpm.percpu_reset clears the gaps.
static constexpr int kMaxCpu = 32;
struct alignas(64) FlmhPerCpu {
    uint64_t smi, lastAbs, maxGapAbs, maxGapAt;
    uint64_t calls, skipNoHwp, skipPkg, skipNotHigher, rescaled, rescaledXcpm, rescaledPkg;
    uint64_t merged, unchanged, native;
    uint64_t lastReq, lastCap, lastPkgReq;
    FlmhHwpState hwp;
    uint32_t hwpHighestCached, highestApplied, gapEpoch;
};
static FlmhPerCpu gCpu[kMaxCpu];
extern "C" int cpu_number(void);

// XCPM is the sole writer on each CPU. Relaxed loads/stores let sysctl sample
// individual fields without a locked read-modify-write on every request.
static inline uint64_t sample(const uint64_t &v) { return __atomic_load_n(&v, __ATOMIC_RELAXED); }
static inline void record(uint64_t &v, uint64_t n) { __atomic_store_n(&v, n, __ATOMIC_RELAXED); }
static inline void countCall(uint64_t &v) { record(v, sample(v) + 1); }

static bool rdmsrSafe64(uint32_t msr, uint64_t &out);
static FlmhIdle::Slot gIdle[kMaxCpu];
static FlmhIdle::Checkpoint gBoot[6];
static FlmhIdle::Timeline gIdleWindow;
static IOLock *gIdleLock;
static thread_call_t gIdleCall;
static uint32_t gIdleEpoch; // odd during sleep, even during an active window
static void idlePower(bool awake);

// Intel macOS absolute ticks are nanoseconds. Reuse the existing hook clock read.
static inline void idleLocal(int c, uint64_t now, uint32_t epoch)
{
    if (c < 0 || c >= kMaxCpu) return;
    gIdle[c].poll(now, [c](uint64_t &a, uint64_t &b) {
        return cpu_number() == c && rdmsrSafe64(MSR_CORE_C6_RESIDENCY, a) &&
               rdmsrSafe64(MSR_CORE_C7_RESIDENCY, b) && cpu_number() == c;
    }, epoch);
}

static void percpuNote(FlmhPerCpu &cpu)
{
    const uint32_t epoch = __atomic_load_n(&gIdleEpoch, __ATOMIC_ACQUIRE);
    const uint64_t now = mach_absolute_time(), last = cpu.gapEpoch == epoch ? sample(cpu.lastAbs) : 0;
    cpu.gapEpoch = epoch;
    idleLocal(int(&cpu - gCpu), now, epoch);
    if (last && now > last && now - last > sample(cpu.maxGapAbs)) {
        record(cpu.maxGapAbs, now - last);
        record(cpu.maxGapAt, now);
    }
    record(cpu.lastAbs, now);
    countCall(cpu.calls);
    if ((sample(cpu.calls) & 63) == 1) record(cpu.smi, rdmsr64(0x34));   // MSR_SMI_COUNT
}

static inline FlmhHwpPolicy policyFor(const FlmhPerCpu &cpu)
{
    return {cpu.hwpHighestCached, gTurboMax, __atomic_load_n(&gOn, __ATOMIC_RELAXED),
            __atomic_load_n(&gAcOnline, __ATOMIC_RELAXED), __atomic_load_n(&gEpp, __ATOMIC_RELAXED),
            __atomic_load_n(&gEppBat, __ATOMIC_RELAXED)};
}

#if defined(__x86_64__)
void flmhHwpLocalCommit(uint64_t raw, uint64_t nextPkg, unsigned flags)
{
    const int c = cpu_number();
    if (c < 0 || c >= kMaxCpu || __atomic_load_n(&gMerge, __ATOMIC_ACQUIRE) != 1) {
        wrmsr64(MSR_HWP_REQUEST, raw);
        return;
    }
    auto &cpu = gCpu[c];
    // The first call on each CPU (also after wake) goes through Apple's
    // unscaled write until the post hook has checked PM_ENABLE and 771h.
    if (!__atomic_load_n(&cpu.hwp.enabled, __ATOMIC_ACQUIRE)) {
        wrmsr64(MSR_HWP_REQUEST, raw);
        cpu.hwp.committed(raw, raw);
        countCall(cpu.native);
        return;
    }
    const auto result = flmh_hwp_local_commit(cpu.hwp, policyFor(cpu), raw, nextPkg, flags,
        [] { return rdmsr64(MSR_HWP_REQUEST_PKG); },
        [] { return rdmsr64(MSR_HWP_REQUEST); },
        [](uint64_t value) { wrmsr64(MSR_HWP_REQUEST, value); });
    switch (result) {
        case FlmhLocalResult::Merged: countCall(cpu.merged); break;
        case FlmhLocalResult::Unchanged: countCall(cpu.unchanged); break;
        case FlmhLocalResult::Native: countCall(cpu.native); break;
    }
}
#endif

static uint64_t flmhSetReq(uint64_t mult, uint64_t a1, uint64_t a2, uint64_t a3)
{
    const uint64_t r = FunctionCast(flmhSetReq, gOrgSetReq)(mult, a1, a2, a3);
    const int c = cpu_number();
    FlmhPerCpu fallback;
    const bool tracked = c >= 0 && c < kMaxCpu;
    FlmhPerCpu &cpu = tracked ? gCpu[c] : fallback;
    if (tracked) percpuNote(cpu);
    else fallback = {};   // preserve HWP handling without indexing outside the table
    if (!gHasHwp) { countCall(cpu.skipNoHwp); return r; }
    // IA32_PM_ENABLE.HWP_Enable (bit 0) is sticky until reset/sleep-wake; cache per CPU
    // (cleared on wake in flmhPlatformPowerState) to avoid a serializing RDMSR on every call.
    if (!tracked || !__atomic_load_n(&cpu.hwp.enabled, __ATOMIC_ACQUIRE)) {
        const uint64_t pm = rdmsr64(MSR_PM_ENABLE);
        if (!(pm & 1)) { countCall(cpu.skipNoHwp); return r; }
        if (!sample(gLastPmEnable)) record(gLastPmEnable, pm);
        record(cpu.lastCap, 0);
    }
    const uint64_t v0 = rdmsr64(MSR_HWP_REQUEST);
    if (!sample(cpu.lastCap)) {
        const uint64_t cap = rdmsr64(MSR_HWP_CAPABILITIES);
        cpu.hwpHighestCached = (uint32_t)(cap & 0xff);
        record(cpu.lastCap, cap);
        if (tracked && cap) __atomic_store_n(&cpu.hwp.enabled, 1, __ATOMIC_RELEASE);
    }
    const uint32_t highest = cpu.hwpHighestCached;
    const uint64_t baseReq = cpu.hwp.resolve(v0);
    const bool fromShadow = cpu.hwp.lastWritten != 0;
    const uint64_t pkg0 = gHasHwpPkg && (baseReq & FLMH_HWP_PKG_CONTROL) ? rdmsr64(MSR_HWP_REQUEST_PKG) : 0;
    record(cpu.lastReq, v0);
    record(cpu.lastPkgReq, pkg0);
    if (baseReq & FLMH_HWP_PKG_CONTROL) countCall(cpu.skipPkg);
    else if (highest <= ((baseReq >> 8) & 0xff)) countCall(cpu.skipNotHigher);
    const auto policy = policyFor(cpu);
    const uint64_t nv = policy.target(baseReq, pkg0);
    if (nv != v0) {
        wrmsr64(MSR_HWP_REQUEST, nv);
        countCall(cpu.rescaled);
        countCall(fromShadow ? cpu.rescaledPkg : cpu.rescaledXcpm);
    }
    if (policy.on && highest > policy.turbo && highest < 255 && ((nv >> 8) & 0xff) == highest &&
        highest > __atomic_load_n(&cpu.highestApplied, __ATOMIC_RELAXED))
        __atomic_store_n(&cpu.highestApplied, highest, __ATOMIC_RELAXED);
    if (tracked) cpu.hwp.committed(baseReq, nv);
    return r;
}

// The routine XCPM uses to write the local CPU's HWP request: push rbp; mov rbp,rsp; push rbx; push rax; mov ebx,edi
// ... and 0x168 bytes in: mov eax,edi; shr edx,0x18; mov ecx,0x774; wrmsr.  Identical at +0x1190 on 25G241 and 25G342;
// other builds are scanned for exactly one such routine before anything is routed.
static const uint8_t kPrologue[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x89, 0xFB};
static const uint8_t kWrite[] = {0x89, 0xF8, 0xC1, 0xEA, 0x18, 0xB9, 0x74, 0x07, 0x00, 0x00, 0x0F, 0x30};
static constexpr size_t kWriteAt = 0x168, kScan = 0x4000;

static bool siteAt(const uint8_t *p)
{
    return !memcmp(p, kPrologue, sizeof(kPrologue)) && !memcmp(p + kWriteAt, kWrite, sizeof(kWrite));
}

static mach_vm_address_t findSite(mach_vm_address_t base)
{
    auto *b = reinterpret_cast<const uint8_t *>(base);
    size_t found = 0, at = 0;
    for (size_t i = 0; i + kWriteAt + sizeof(kWrite) < kScan; i++)
        if (siteAt(b + i)) { found++; at = i; }
    if (found != 1) return 0;
    gRouteOff = at;
    return base + at;
}

// XCPM's idle table for the spoofed CPU: 24-byte entries, MWAIT hint at +4, enable at +8.  On the FLMH spoof the
// entries 0/2/6 are expected to be C10 (0x60), C8 (0x40) and C3 (0x10).  Tahoe 25G342 ships with all 8 states
// already enabled natively (1,1,1): C8/C10 are active without kernel patching and must not be downgraded.
static int cstSet(bool on)
{
    uint8_t *tab = gCstTablePtr ? *reinterpret_cast<uint8_t **>(gCstTablePtr) : nullptr;
    if (!tab) return 2;
    auto hint = [&](int i) { return *reinterpret_cast<volatile uint32_t *>(tab + i * 24 + 4); };
    auto en = [&](int i) { return reinterpret_cast<volatile uint32_t *>(tab + i * 24 + 8); };
    const FlmhIdleLayout layout = flmh_idle_layout(hint(0), hint(2), hint(6), *en(0), *en(2), *en(6));
    if (layout == FLMH_IDLE_INVALID) return 3;
    if (layout == FLMH_IDLE_ALL_ENABLED) return on ? 1 : 5;
    const uint32_t want = on ? 1 : 0;
    if (*en(0) == want && *en(2) == want && *en(6) == !want) return on ? 1 : 0;
    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) return 4;
    *en(0) = want; *en(2) = want; *en(6) = !want;
    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
    return on ? 1 : 0;
}

static char gCstHints[96];
static void cstDescribe()
{
    uint8_t *tab = gCstTablePtr ? *reinterpret_cast<uint8_t **>(gCstTablePtr) : nullptr;
    if (!tab) { snprintf(gCstHints, sizeof(gCstHints), "no table"); return; }
    size_t n = 0;
    for (int i = 0; i < 8 && n < sizeof(gCstHints); i++) {
        const int w = snprintf(gCstHints + n, sizeof(gCstHints) - n, "%s%x:%u", i ? " " : "",
                               *reinterpret_cast<uint32_t *>(tab + i * 24 + 4), *reinterpret_cast<uint32_t *>(tab + i * 24 + 8));
        if (w <= 0) break;
        n += (size_t)w;
    }
    auto hint = [&](int i) { return *reinterpret_cast<volatile uint32_t *>(tab + i * 24 + 4); };
    auto en = [&](int i) { return *reinterpret_cast<volatile uint32_t *>(tab + i * 24 + 8); };
    if (gCst == 0 && flmh_idle_layout(hint(0), hint(2), hint(6), en(0), en(2), en(6)) == FLMH_IDLE_ALL_ENABLED)
        gCst = 1;
}

// Called under gPl1Lock only. Verify PL1 itself, since firmware can change PL2 independently.
static int msrPl1Apply(int watts)
{
    if (!gPowerUnitMsr) return ENODEV;
    const uint64_t cur = rdmsr64(MSR_PKG_POWER_LIMIT);
    if (cur & FLMH_RAPL_LOCK_BIT) return EPERM;
    if (!watts && !gBiosPl1Msr) return ENODEV;
    if (watts && (watts < (int)kPl1MinW || watts > (int)kPl1MaxW)) return EINVAL;
    if (((uint64_t)watts << flmh_rapl_unit_shift(gPowerUnitMsr)) > FLMH_RAPL_PL1_MASK) return EINVAL;
    const uint64_t nv = watts ? flmh_rapl_set_pl1(gPowerUnitMsr, cur, (uint32_t)watts, kPl1MinW, kPl1MaxW)
                              : flmh_rapl_restore_pl1(cur, gBiosPl1Msr);
    if (nv == cur) return 0;
    wrmsr64(MSR_PKG_POWER_LIMIT, nv);
    return ((rdmsr64(MSR_PKG_POWER_LIMIT) ^ nv) & FLMH_RAPL_PL1_FIELD_MASK) ? EIO : 0;
}

// Thread contexts only (profile thread_call, IOKit setPowerState, sysctl).
// Never take a sleeping lock from flmhSetReq or hold it across user copies.
static int updatePl1(const int *request = nullptr)
{
    if (!gPl1Lock) return ENODEV;
    struct {
        void lock() { IOLockLock(gPl1Lock); }
        void unlock() { IOLockUnlock(gPl1Lock); }
    } guard;
    return gPl1.update(guard, gPl1Boot, request, msrPl1Apply);
}

static int readPl1(int *target = nullptr)
{
    if (!gPl1Lock || !gPowerUnitMsr) return -1;
    IOLockLock(gPl1Lock);
    const int watts = (int)flmh_rapl_pl1_watts(gPowerUnitMsr, rdmsr64(MSR_PKG_POWER_LIMIT));
    if (target) *target = gPl1.committed;
    IOLockUnlock(gPl1Lock);
    return watts;
}

static void updatePowerSourceFor(IOService *svc)
{
    if (!svc || !gPsLock) return;
    OSObject *obj = svc->copyProperty("ExternalConnected");
    int val = -1;
    if (auto *b = OSDynamicCast(OSBoolean, obj)) val = b->isTrue() ? 1 : 0;
    OSSafeReleaseNULL(obj);
    IOLockLock(gPsLock);
    if (gPsProvider == svc) __atomic_store_n(&gAcOnline, val, __ATOMIC_RELEASE);
    IOLockUnlock(gPsLock);
}

static void refreshPowerSource()
{
    if (!gPsLock) return;
    IOLockLock(gPsLock);
    IOService *svc = gPsProvider;
    if (svc) svc->retain();
    IOLockUnlock(gPsLock);
    if (svc) {
        updatePowerSourceFor(svc);
        svc->release();
    }
}

void flmhPlatformPowerState(bool awake)
{
    if (!awake) idlePower(false);
    for (auto &cpu : gCpu) cpu.hwp.wake();
    if (!awake) return;
    refreshPowerSource();
    if (gRoute == 1) (void)updatePl1();
    idlePower(true);
}

static IOReturn onPowerSourceMsg(void *, void *, UInt32 messageType, IOService *provider, void *, vm_size_t)
{
    if (!provider || !gPsLock) return kIOReturnSuccess;
    if (messageType == kIOMessageServiceIsTerminated) {
        IONotifier *old = nullptr;
        IOLockLock(gPsLock);
        if (gPsProvider == provider) {
            old = gPsInterestNotifier;
            gPsInterestNotifier = nullptr;
            gPsProvider = nullptr;
            __atomic_store_n(&gAcOnline, -1, __ATOMIC_RELEASE);
        }
        IOLockUnlock(gPsLock);
        if (old) old->remove();
        return kIOReturnSuccess;
    }
    updatePowerSourceFor(provider);
    return kIOReturnSuccess;
}

static bool onPowerSourceMatched(void *, void *, IOService *newService, IONotifier *)
{
    if (!newService || !gPsLock) return true;
    IOLockLock(gPsLock);
    if (gPsProvider || gPsRegistering) {
        IOLockUnlock(gPsLock);
        return true;
    }
    gPsRegistering = true;
    gPsProvider = newService;
    IOLockUnlock(gPsLock);

    IONotifier *n = newService->registerInterest(gIOGeneralInterest, onPowerSourceMsg, nullptr, nullptr);

    IONotifier *drop = nullptr;
    bool active = false;
    IOLockLock(gPsLock);
    gPsRegistering = false;
    if (!n) {
        if (gPsProvider == newService) gPsProvider = nullptr;
    } else if (gPsProvider != newService) {
        drop = n;
    } else {
        gPsInterestNotifier = n;
        active = true;
    }
    IOLockUnlock(gPsLock);

    if (drop) drop->remove();
    else if (active) updatePowerSourceFor(newService);
    return true;
}

static FlmhIdle::Point packagePoint()
{
    auto counter = [](uint32_t msr) {
        uint64_t value = UINT64_MAX;
        rdmsrSafe64(msr, value);
        return value;
    };
    FlmhIdle::Point p{};
    p.uptime_ms = mach_absolute_time() / FlmhIdle::Millisecond;
    p.pc2 = counter(MSR_PKG_C2_RESIDENCY);
    p.pc3 = counter(MSR_PKG_C3_RESIDENCY);
    p.pc6 = counter(MSR_PKG_C6_RESIDENCY);
    p.pc7 = counter(MSR_PKG_C7_RESIDENCY);
    p.pc8 = counter(MSR_PKG_C8_RESIDENCY);
    p.pc9 = counter(MSR_PKG_C9_RESIDENCY);
    p.pc10 = counter(MSR_PKG_C10_RESIDENCY);
    p.epoch = __atomic_load_n(&gIdleEpoch, __ATOMIC_ACQUIRE);
    const uint64_t e2 = counter(MSR_PKG_CST_CONFIG_CONTROL);
    p.e2_limit = e2 == UINT64_MAX ? -1 : int(flmh_cst_cfg_limit(e2));
    p.hwp_on = __atomic_load_n(&gOn, __ATOMIC_ACQUIRE);
    for (const auto &cpu : gCpu) p.rescaled_total += sample(cpu.rescaled);
    return p;
}

// The plugin is resident (no unload callback). Anchor deadlines at activation
// so a late callback does not shift the remaining observation windows.
static void idleCheckpointLocked()
{
    const int i = gIdleWindow.take(mach_absolute_time());
    if (i >= 0) gBoot[i].publish(packagePoint());
    if (gIdleCall && gIdleWindow.next()) thread_call_enter_delayed(gIdleCall, gIdleWindow.next());
}

static void idleCheckpoint(thread_call_param_t, thread_call_param_t)
{
    IOLockLock(gIdleLock);
    idleCheckpointLocked();
    IOLockUnlock(gIdleLock);
}

static void idlePower(bool awake)
{
    if (!gIdleLock) return;
    IOLockLock(gIdleLock);
    const uint32_t old = __atomic_load_n(&gIdleEpoch, __ATOMIC_RELAXED);
    const bool wasSleeping = (old & 1u) != 0;
    if (wasSleeping == awake) {
        __atomic_store_n(&gIdleEpoch, old + 1, __ATOMIC_RELEASE);
        if (gIdleCall) thread_call_cancel(gIdleCall);
        gIdleWindow.pause();
        for (auto &point : gBoot) point = {};
        if (awake) {
            gIdleWindow.begin(mach_absolute_time(), true);
            idleCheckpointLocked();
        }
    }
    IOLockUnlock(gIdleLock);
}

// Matching may invoke a callback synchronously. Keep it off the patcher's
// thread. Until ExternalConnected is known the HWP policy inherits XCPM EPP.
static void watchPowerSource(thread_call_param_t, thread_call_param_t call)
{
    if (gPsLock && !gPsMatchNotifier) {
        if (OSDictionary *match = IOService::serviceMatching("IOPMPowerSource")) {
            gPsMatchNotifier = IOService::addMatchingNotification(gIOMatchedNotification, match,
                                                                  onPowerSourceMatched, nullptr, nullptr, 0);
            match->release();
        }
    }
    thread_call_free(static_cast<thread_call_t>(call));
}

// Only the opt-in package changes belong to the 20 s checkpoint. Never
// overwrite an early user override of debug.flmhpm.on here or on wake.
static void applyPackageProfile(thread_call_param_t, thread_call_param_t call)
{
    thread_call_free(static_cast<thread_call_t>(call));
    if (gIdleLock) {
        IOLockLock(gIdleLock);
        if (!__atomic_load_n(&gIdleEpoch, __ATOMIC_RELAXED)) gBoot[2].publish(packagePoint());
        IOLockUnlock(gIdleLock);
    }
    if (gCstWant) gCst = cstSet(true);
    cstDescribe();
    (void)updatePl1();
    int pl1Want = -1;
    const int curPl1 = readPl1(&pl1Want);
    SYSLOG("flmhpm", "profile: route %d (+0x%llx), rescale %d, turbo_max %u, ac %d, EPP(ac=%d,bat=%d), C8/C10 %d, msr_pl1 %dW (want %dW), idle table [%s]",
           gRoute, gRouteOff, __atomic_load_n(&gOn, __ATOMIC_RELAXED), gTurboMax, __atomic_load_n(&gAcOnline, __ATOMIC_RELAXED),
           __atomic_load_n(&gEpp, __ATOMIC_RELAXED), __atomic_load_n(&gEppBat, __ATOMIC_RELAXED), gCst, curPl1, pl1Want, gCstHints);
}

template <int *Var, bool Writable, int Lo, int Hi>
static int sysctlAtomicInt SYSCTL_HANDLER_ARGS
{
    int v = __atomic_load_n(Var, __ATOMIC_RELAXED);
    int err = SYSCTL_OUT(req, &v, sizeof(v));
    if (err || !req->newptr) return err;
    if (!Writable) return EPERM;
    if ((err = SYSCTL_IN(req, &v, sizeof(v)))) return err;
    if (v < Lo || v > Hi) return EINVAL;
    __atomic_store_n(Var, v, __ATOMIC_RELEASE);
    return 0;
}

static int sysctlPkgTemp SYSCTL_HANDLER_ARGS
{
    int v = gHasPkgTherm ? flmh_pkg_temp_c(rdmsr64(MSR_TEMPERATURE_TARGET), rdmsr64(MSR_IA32_PKG_THERM_STATUS)) : -1;
    return SYSCTL_OUT(req, &v, sizeof(v));
}

static int sysctlTjMax SYSCTL_HANDLER_ARGS
{
    int v = gHasPkgTherm ? flmh_pkg_tjmax_c(rdmsr64(MSR_TEMPERATURE_TARGET)) : -1;
    return SYSCTL_OUT(req, &v, sizeof(v));
}

static int sysctlMsrPl1 SYSCTL_HANDLER_ARGS
{
    int v = readPl1();
    int err = SYSCTL_OUT(req, &v, sizeof(v));
    if (err || !req->newptr) return err;
    if ((err = SYSCTL_IN(req, &v, sizeof(v)))) return err;
    return updatePl1(&v);
}

static bool rdmsrSafe64(uint32_t msr, uint64_t &out)
{
    uint32_t lo = 0, hi = 0;
    if (rdmsr_carefully(msr, &lo, &hi) != 0) return false;
    out = ((uint64_t)hi << 32) | lo;
    return true;
}

static size_t appendMsrU64(char *buf, size_t cap, size_t pos, const char *name, uint32_t msr)
{
    if (pos >= cap) return pos;
    uint64_t v = 0;
    const int w = rdmsrSafe64(msr, v)
        ? snprintf(buf + pos, cap - pos, " %s=%llu", name, (unsigned long long)v)
        : snprintf(buf + pos, cap - pos, " %s=na", name);
    return (w > 0 && pos + (size_t)w < cap) ? pos + (size_t)w : cap - 1;
}

static int sysctlIdleDiag SYSCTL_HANDLER_ARGS
{
    if (!gIdleLock) return ENODEV;
    const uint32_t epoch = __atomic_load_n(&gIdleEpoch, __ATOMIC_ACQUIRE);
    idleLocal(cpu_number(), mach_absolute_time(), epoch);
    constexpr size_t kOutCap = 3584, kScratchCap = 2304, kAllocBytes = kOutCap + kScratchCap;
    char *mem = static_cast<char *>(IOMalloc(kAllocBytes));
    if (!mem) return ENOMEM;
    IOLockLock(gIdleLock);
    if (__atomic_load_n(&gIdleEpoch, __ATOMIC_RELAXED) & 1u) {
        IOLockUnlock(gIdleLock);
        IOFree(mem, kAllocBytes);
        return EBUSY;
    }
    const auto current = packagePoint();
    const size_t n = FlmhIdle::format(mem, kOutCap, current, __atomic_load_n(&gEpp, __ATOMIC_RELAXED),
                                      gCst, gBoot, gIdle, kMaxCpu, mach_absolute_time(),
                                      mem + kOutCap, kScratchCap);
    IOLockUnlock(gIdleLock);
    const int err = SYSCTL_OUT(req, mem, n + 1);
    IOFree(mem, kAllocBytes);
    return err;
}

static int sysctlCstateInfo SYSCTL_HANDLER_ARGS
{
    char buf[384];
    uint32_t a = 0, b = 0, c = 0, d = 0;
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(5), "c"(0));
    uint64_t e2 = 0;
    const bool hasE2 = rdmsrSafe64(MSR_PKG_CST_CONFIG_CONTROL, e2);
    size_t pos = 0;
    const int head = hasE2
        ? snprintf(buf, sizeof(buf),
                   "cpu=%d mwait_sub=0x%08x e2=0x%llx(lim=%u lock=%u c3d=%u c1d=%u c3u=%u c1u=%u)",
                   cpu_number(), d, (unsigned long long)e2,
                   flmh_cst_cfg_limit(e2), flmh_cst_cfg_locked(e2),
                   flmh_cst_cfg_c3_demote(e2), flmh_cst_cfg_c1_demote(e2),
                   flmh_cst_cfg_c3_undemote(e2), flmh_cst_cfg_c1_undemote(e2))
        : snprintf(buf, sizeof(buf), "cpu=%d mwait_sub=0x%08x e2=na", cpu_number(), d);
    pos = (head > 0 && (size_t)head < sizeof(buf)) ? (size_t)head : sizeof(buf) - 1;
    pos = appendMsrU64(buf, sizeof(buf), pos, "cc6", MSR_CORE_C6_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "cc7", MSR_CORE_C7_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc2", MSR_PKG_C2_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc3", MSR_PKG_C3_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc6", MSR_PKG_C6_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc7", MSR_PKG_C7_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc8", MSR_PKG_C8_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc9", MSR_PKG_C9_RESIDENCY);
    pos = appendMsrU64(buf, sizeof(buf), pos, "pc10", MSR_PKG_C10_RESIDENCY);
    buf[pos] = 0;
    return SYSCTL_OUT(req, buf, pos + 1);
}

static int sysctlMsrPlInfo SYSCTL_HANDLER_ARGS
{
    char buf[256];
    const uint64_t lim = gPowerUnitMsr ? rdmsr64(MSR_PKG_POWER_LIMIT) : 0;
    const uint32_t biosW = gPowerUnitMsr ? flmh_rapl_pl1_watts(gPowerUnitMsr, gBiosPl1Msr) : 0;
    const uint32_t pl1W  = gPowerUnitMsr ? flmh_rapl_pl1_watts(gPowerUnitMsr, lim) : 0;
    const uint32_t pl2W  = gPowerUnitMsr ? flmh_rapl_pl2_watts(gPowerUnitMsr, lim) : 0;
    const int lock = (lim & FLMH_RAPL_LOCK_BIT) ? 1 : 0;
    const uint32_t sh = flmh_rapl_unit_shift(gPowerUnitMsr);
    const int temp = gHasPkgTherm ? flmh_pkg_temp_c(rdmsr64(MSR_TEMPERATURE_TARGET), rdmsr64(MSR_IA32_PKG_THERM_STATUS)) : -1;
    const int tj = gHasPkgTherm ? flmh_pkg_tjmax_c(rdmsr64(MSR_TEMPERATURE_TARGET)) : -1;
    const uint64_t ia = gHasHwp ? rdmsr64(MSR_IA32_PERF_LIMIT_REASONS) : 0;
    const uint64_t gt = gHasHwp ? rdmsr64(MSR_GT_PERF_LIMIT_REASONS) : 0;
    const int n = snprintf(buf, sizeof(buf),
        "bios_pl1=%uW pl1=%uW pl2=%uW lock=%d unit=1/%uW temp=%dC tjmax=%dC | ia_act=0x%04x ia_log=0x%04x gt_act=0x%04x",
        biosW, pl1W, pl2W, lock, 1u << sh, temp, tj,
        (unsigned)(ia & 0xFFFFu), (unsigned)((ia >> 16) & 0xFFFFu), (unsigned)(gt & 0xFFFFu));
    const size_t len = (n > 0 && (size_t)n < sizeof(buf)) ? (size_t)n : sizeof(buf) - 1;
    buf[len] = 0;
    return SYSCTL_OUT(req, buf, len + 1);
}

static IOACPIPlatformDevice *findAcpiDev(const char *devName, const char *hidMatch)
{
    const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
    if (!plane) return nullptr;
    IORegistryIterator *it = IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively);
    if (!it) return nullptr;
    OSString *sym = OSString::withCStringNoCopy(devName);
    if (!sym) { it->release(); return nullptr; }
    IOACPIPlatformDevice *found = nullptr;
    while (IORegistryEntry *e = it->getNextObject()) {
        if (!e->compareName(sym)) continue;
        auto *dev = OSDynamicCast(IOACPIPlatformDevice, e);
        if (!dev) continue;
        if (hidMatch) {
            OSObject *prop = dev->copyProperty("name");
            bool ok = false;
            if (auto *d = OSDynamicCast(OSData, prop)) {
                const size_t hlen = strlen(hidMatch);
                if (d->getLength() >= hlen && !memcmp(d->getBytesNoCopy(), hidMatch, hlen)) ok = true;
            } else if (auto *s = OSDynamicCast(OSString, prop)) {
                ok = s->isEqualTo(hidMatch);
            }
            OSSafeReleaseNULL(prop);
            if (!ok) continue;
        }
        dev->retain();
        found = dev;
        break;
    }
    sym->release();
    it->release();
    return found;
}

static uint64_t batteryPackageValue(IOACPIPlatformDevice *bat, const char *method)
{
    OSObject *result = nullptr;
    uint64_t value = 0;
    if (bat->evaluateObject(method, &result) == kIOReturnSuccess) {
        auto *array = OSDynamicCast(OSArray, result);
        if (array && array->getCount() == 1) {
            auto *number = OSDynamicCast(OSNumber, array->getObject(0));
            if (number) value = number->unsigned64BitValue();
        }
    }
    OSSafeReleaseNULL(result);
    return value;
}

// Worker only. Reuse the serialized, read-only SSDT-BTMP method (including
// presence and torn-read checks). Never take an EC lock or use the SMBus
// default cached after SMCBatteryManager disables a failed supplement.
bool flmhReadBattery(uint64_t &dk)
{
    auto *bat = findAcpiDev("BAT0", "PNP0C0A");
    if (!bat) return false;
    const bool owned = telemetry::batterySmBusOnly(batteryPackageValue(bat, "CBIS"));
    if (owned) dk = batteryPackageValue(bat, "CBSS");
    bat->release();
    return owned;
}

// Extract first payload byte buffer from direct OSData or Huawei 2-element OSArray({buf/int, buf}).
static size_t extractAcpiBytes(OSObject *obj, uint8_t *out, size_t cap)
{
    if (!obj || !out || !cap) return 0;
    if (auto *d = OSDynamicCast(OSData, obj)) {
        const size_t n = d->getLength() < cap ? d->getLength() : cap;
        memcpy(out, d->getBytesNoCopy(), n);
        return n;
    }
    if (auto *arr = OSDynamicCast(OSArray, obj)) {
        // Huawei WMAA returns Package(2) where element [1] (or [0]) is the response Buffer.
        for (int idx = (int)arr->getCount() - 1; idx >= 0; idx--) {
            if (auto *d = OSDynamicCast(OSData, arr->getObject((unsigned)idx))) {
                const size_t n = d->getLength() < cap ? d->getLength() : cap;
                memcpy(out, d->getBytesNoCopy(), n);
                return n;
            }
        }
    }
    if (auto *num = OSDynamicCast(OSNumber, obj)) {
        uint64_t v = num->unsigned64BitValue();
        const size_t n = sizeof(v) < cap ? sizeof(v) : cap;
        memcpy(out, &v, n);
        return n;
    }
    return 0;
}

// Called only from the sensor thread call. Unlike fan queries, LKSB has
// no integer fallback and accepts only Package(2)[1] as response data.
kbd::Reply flmhKeyboard(bool write, int level)
{
    uint8_t bytes[32];
    if (!kbd::command(write, level, bytes)) return {kbd::Invalid};
    auto *wmi = findAcpiDev("WMI1", "PNP0C14");
    if (!wmi || wmi->validateObject("WMAA") != kIOReturnSuccess) {
        OSSafeReleaseNULL(wmi);
        return {kbd::NoDevice};
    }
    OSObject *args[] = {OSNumber::withNumber(0ULL, 32), OSNumber::withNumber(1ULL, 32),
                        OSData::withBytes(bytes, sizeof(bytes))};
    OSObject *result = nullptr;
    kbd::Reply reply {kbd::Transport};
    if (args[0] && args[1] && args[2] &&
        wmi->evaluateObject("WMAA", &result, args, 3) == kIOReturnSuccess) {
        auto *package = OSDynamicCast(OSArray, result);
        unsigned count = package ? package->getCount() : 0;
        auto *payload = count == 2 ? OSDynamicCast(OSData, package->getObject(1)) : nullptr;
        reply = kbd::parse(write, count, payload ? static_cast<const uint8_t *>(payload->getBytesNoCopy()) : nullptr,
                           payload ? payload->getLength() : 0);
    }
    OSSafeReleaseNULL(result);
    for (auto &arg : args) OSSafeReleaseNULL(arg);
    wmi->release();
    return reply;
}

static int queryFan(IOACPIPlatformDevice *wmi, unsigned index,
                            uint8_t *outBytes, size_t *outLen)
{
    const char *method = "WMAA";
    const uint64_t cmd = index ? 0x010802ULL : 0x000802ULL;
    if (!wmi || index > 1 || !outBytes || !outLen) return -1;
    OSObject *p[3] = {nullptr, nullptr, nullptr};
    p[0] = OSNumber::withNumber(0ULL, 32);
    p[1] = OSNumber::withNumber(1ULL, 32);
    uint8_t argBuf[32] = {0};
    for (int i = 0; i < 8; i++) argBuf[i] = (uint8_t)((cmd >> (i * 8)) & 0xFFu);
    p[2] = OSData::withBytes(argBuf, sizeof(argBuf));
    if (!p[0] || !p[1] || !p[2]) {
        OSSafeReleaseNULL(p[0]);
        OSSafeReleaseNULL(p[1]);
        OSSafeReleaseNULL(p[2]);
        *outLen = 0;
        return -1;
    }
    OSObject *res = nullptr;
    IOReturn rc = wmi->evaluateObject(method, &res, p, 3);
    OSSafeReleaseNULL(p[2]);
    if (rc != kIOReturnSuccess || !res) {
        OSSafeReleaseNULL(res);
        p[2] = OSNumber::withNumber(cmd, 64);
        if (p[2]) {
            rc = wmi->evaluateObject(method, &res, p, 3);
            OSSafeReleaseNULL(p[2]);
        } else {
            rc = kIOReturnNoMemory;
        }
    }
    OSSafeReleaseNULL(p[0]);
    OSSafeReleaseNULL(p[1]);
    size_t got = (rc == kIOReturnSuccess && res) ? extractAcpiBytes(res, outBytes, *outLen) : 0;
    *outLen = got;
    OSSafeReleaseNULL(res);
    return (rc == kIOReturnSuccess && got > 0) ? 0 : -1;
}

// Return a per-fan success mask. A stationary fan is a successful zero.
extern "C" uint32_t flmhReadWmiFans(uint32_t *fan0, uint32_t *fan1)
{
    if (!fan0 || !fan1) return 0;
    IOACPIPlatformDevice *wmi = findAcpiDev("WMI1", "PNP0C14");
    if (!wmi || wmi->validateObject("WMAA") != kIOReturnSuccess) { if (wmi) wmi->release(); return 0; }
    uint32_t r0 = 0, r1 = 0;
    uint32_t mask = 0;
    for (unsigned i = 0; i < 2; i++) {
        uint8_t out[32] = {0}; size_t len = sizeof(out);
        if (queryFan(wmi, i, out, &len) != 0 || len < 3 || out[0] != 0) continue;
        uint32_t rpm = (uint32_t)out[1] | ((uint32_t)out[2] << 8);
        if (i) r1 = rpm; else r0 = rpm;
        mask |= 1u << i;
    }
    wmi->release();
    *fan0 = r0; *fan1 = r1;
    return mask;
}

static int sysctlCst SYSCTL_HANDLER_ARGS
{
    int v = gCst;
    int err = SYSCTL_OUT(req, &v, sizeof(v));
    if (err || !req->newptr) return err;
    if ((err = SYSCTL_IN(req, &v, sizeof(v)))) return err;
    const bool want = v != 0;
    const int rc = cstSet(want);
    cstDescribe();
    if (rc == 5) {
        gCst = 1;
        return ENOTSUP;
    }
    gCstWant = want;
    gCst = rc;
    return gCst >= 2 ? EIO : 0;
}

template <uint64_t FlmhPerCpu::*Field>
static int sysctlCpuSum SYSCTL_HANDLER_ARGS
{
    uint64_t value = 0;
    for (const auto &cpu : gCpu) value += sample(cpu.*Field);
    return SYSCTL_OUT(req, &value, sizeof(value));
}

template <uint64_t FlmhPerCpu::*Field>
static int sysctlCpuLast SYSCTL_HANDLER_ARGS
{
    uint64_t newest = 0, value = 0;
    for (const auto &cpu : gCpu) {
        const uint64_t when = sample(cpu.lastAbs);
        if (when > newest) { newest = when; value = sample(cpu.*Field); }
    }
    return SYSCTL_OUT(req, &value, sizeof(value));
}

static int sysctlHighest SYSCTL_HANDLER_ARGS
{
    // Fold maxima on read so even simultaneous first boosts never contend.
    for (const auto &cpu : gCpu) {
        const int highest = (int)__atomic_load_n(&cpu.highestApplied, __ATOMIC_RELAXED);
        if (highest > gHighestSeen) gHighestSeen = highest;
    }
    return SYSCTL_OUT(req, &gHighestSeen, sizeof(gHighestSeen));
}

SYSCTL_NODE(_debug, OID_AUTO, flmhpm, CTLFLAG_RW, 0, "FLMH hybrid P-core HWP rescale");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, on, CTLTYPE_INT | CTLFLAG_RW, nullptr, 0,
            (sysctlAtomicInt<&gOn, true, 0, 1>), "I", "1 = rescale P-core HWP requests (root, live)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, epp, CTLTYPE_INT | CTLFLAG_RW, nullptr, 0,
            (sysctlAtomicInt<&gEpp, true, -1, 255>), "I", "AC EPP override 0..255, -1 = XCPM's (root, live)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, epp_bat, CTLTYPE_INT | CTLFLAG_RW, nullptr, 0,
            (sysctlAtomicInt<&gEppBat, true, -1, 255>), "I", "battery EPP override 0..255, -1 = XCPM's (root, live)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, ac, CTLTYPE_INT | CTLFLAG_RD, nullptr, 0,
            (sysctlAtomicInt<&gAcOnline, false, -1, 1>), "I", "live power source: 1=AC, 0=battery, -1=unknown");
SYSCTL_UINT(_debug_flmhpm, OID_AUTO, turbo_max, CTLFLAG_RD, &gTurboMax, 0, "MSR_TURBO_RATIO_LIMIT 1-core turbo ratio (100 MHz units)");
SYSCTL_INT(_debug_flmhpm, OID_AUTO, route, CTLFLAG_RD, &gRoute, 0, "1 routed, 2 symbol missing, 3 site not found, 4 route failed");
SYSCTL_QUAD(_debug_flmhpm, OID_AUTO, route_off, CTLFLAG_RD, &gRouteOff, "routed site offset from _xcpm_enable_pstate_ctrs");
SYSCTL_INT(_debug_flmhpm, OID_AUTO, merge, CTLFLAG_RD, &gMerge, 0,
           "0 post hook only, 1 merged, 2 no package HWP, 3 unknown XCPM layout, 4 short route failed");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, merged, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::merged>, "Q", "P-core 774h requests converted before the single write");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, unchanged, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::unchanged>, "Q", "774h writes elided after hardware readback");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, native_writes, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::native>, "Q", "unmodified local writes through the package-mode bridge");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, rescaled, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::rescaled>, "Q", "post-hook 774h writes, excludes merged local writes");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, rescaled_xcpm, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::rescaledXcpm>, "Q", "HWP rewrites after XCPM wrote MSR 0x774");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, rescaled_pkg, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::rescaledPkg>, "Q", "HWP rewrites tracking MSR 0x772 package updates");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, highest, CTLTYPE_INT | CTLFLAG_RD, nullptr, 0, sysctlHighest, "I", "largest P-core HWP highest applied");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, cst, CTLTYPE_INT | CTLFLAG_RW, nullptr, 0, sysctlCst, "I", "1 = C8/C10 on (root, live)");
static int gHwpCaps = 0;
SYSCTL_INT(_debug_flmhpm, OID_AUTO, hwp_caps, CTLFLAG_RD, &gHwpCaps, 0, "bit0 HWP, bit1 HWP package request (CPUID 06H)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, calls, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::calls>, "Q", "XCPM request routine calls");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, skip_nohwp, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::skipNoHwp>, "Q", "calls with IA32_PM_ENABLE.HWP = 0");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, skip_pkg, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::skipPkg>, "Q", "requests under package control (bit 42)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, skip_nothigher, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuSum<&FlmhPerCpu::skipNotHigher>, "Q", "cores whose highest <= requested max (E-cores)");
SYSCTL_QUAD(_debug_flmhpm, OID_AUTO, last_pm_enable, CTLFLAG_RD, &gLastPmEnable, "MSR 0x770 at HWP enable");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, last_req, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuLast<&FlmhPerCpu::lastReq>, "Q", "MSR 0x774 at the last call (after Apple's write)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, last_cap, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuLast<&FlmhPerCpu::lastCap>, "Q", "MSR 0x771 at the last call");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, last_pkg_req, CTLTYPE_QUAD | CTLFLAG_RD, nullptr, 0,
            sysctlCpuLast<&FlmhPerCpu::lastPkgReq>, "Q", "MSR 0x772 at the last call, zero without package control");
static int sysctlPercpu SYSCTL_HANDLER_ARGS
{
    constexpr size_t capacity = kMaxCpu * 320;
    char *buf = static_cast<char *>(IOMalloc(capacity));
    if (!buf) return ENOMEM;
    size_t n = 0;
    const uint64_t now = mach_absolute_time();
    for (int c = 0; c < kMaxCpu && n < capacity; c++) {
        const auto &cpu = gCpu[c];
        const uint64_t calls = sample(cpu.calls), at = sample(cpu.maxGapAt);
        if (!calls) continue;
        uint64_t gapNs = 0, agoNs = 0;
        absolutetime_to_nanoseconds(sample(cpu.maxGapAbs), &gapNs);
        if (at && now > at) absolutetime_to_nanoseconds(now - at, &agoNs);
        const int w = snprintf(buf + n, capacity - n,
                               "cpu%d smi=%llu calls=%llu rescaled=%llu(x=%llu,p=%llu) maxgap_ms=%llu (%llu s ago)"
                               " merged=%llu unchanged=%llu native=%llu highest=%u\n",
                               c, sample(cpu.smi), calls,
                               sample(cpu.rescaled), sample(cpu.rescaledXcpm), sample(cpu.rescaledPkg),
                               gapNs / 1000000ULL, agoNs / 1000000000ULL,
                               sample(cpu.merged), sample(cpu.unchanged), sample(cpu.native),
                               (unsigned)(sample(cpu.lastCap) & 255u));
        if (w <= 0) break;
        n += (size_t)w;
    }
    if (n >= capacity) n = capacity - 1;
    buf[n] = 0;
    const int result = SYSCTL_OUT(req, buf, n + 1);
    IOFree(buf, capacity);
    return result;
}
static int sysctlPercpuReset SYSCTL_HANDLER_ARGS
{
    int v = 0;
    int err = SYSCTL_OUT(req, &v, sizeof(v));
    if (err || !req->newptr) return err;
    if ((err = SYSCTL_IN(req, &v, sizeof(v)))) return err;
    for (auto &cpu : gCpu) { record(cpu.maxGapAbs, 0); record(cpu.maxGapAt, 0); }
    return 0;
}
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, percpu, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, sysctlPercpu, "A",
            "per CPU: SMI count, XCPM calls, longest gap between calls");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, percpu_reset, CTLTYPE_INT | CTLFLAG_RW, nullptr, 0, sysctlPercpuReset, "I",
            "write anything to clear the per-CPU longest gaps (root)");
SYSCTL_STRING(_debug_flmhpm, OID_AUTO, idle_table, CTLFLAG_RD, gCstHints, sizeof(gCstHints), "XCPM idle table hint:enable");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, pkg_temp, CTLTYPE_INT | CTLFLAG_RD, nullptr, 0, sysctlPkgTemp, "I",
            "live CPU package temperature in Celsius (MSR 0x1A2/0x1B1)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, tjmax, CTLTYPE_INT | CTLFLAG_RD, nullptr, 0, sysctlTjMax, "I",
            "CPU TjMax in Celsius (MSR 0x1A2)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, msr_pl1, CTLTYPE_INT | CTLFLAG_RW, nullptr, 0, sysctlMsrPl1, "I",
            "MSR 0x610 package PL1 in watts (root: 0=BIOS, 15..65)");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, msr_pl_info, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, sysctlMsrPlInfo, "A",
            "live RAPL MSR 0x610, package temp and active perf limit reasons");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, idle_diag, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, sysctlIdleDiag, "A",
            "Package boot checkpoints and passive per-CPU idle counters");
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, cstate_info, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, sysctlCstateInfo, "A",
            "read-only MSR 0xE2 and core/package C-state residency counters");
static void onPatcherLoad(void *, KernelPatcher &patcher)
{
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(6), "c"(0));
    // Require HWP and hardware EPP before accessing the local request.
    if ((a & 0x480u) != 0x480u) return;
    if (!flmh_mtl_cpu()) return;
    gHasPkgTherm = ((a >> 6) & 1) != 0;
    gHasHwp = (a >> 7) & 1; gHasHwpPkg = (a >> 11) & 1;
    gHwpCaps = (gHasHwp ? 1 : 0) | (gHasHwpPkg ? 2 : 0);
    if (gHasHwp) {
        gPowerUnitMsr = rdmsr64(MSR_RAPL_POWER_UNIT);
        gBiosPl1Msr = rdmsr64(MSR_PKG_POWER_LIMIT);
        uint32_t trlLo = 0, trlHi = 0;
        if (rdmsr_carefully(MSR_TURBO_RATIO_LIMIT, &trlLo, &trlHi) == 0) {
            const uint32_t trl = trlLo & 0xffu;
            if (trl >= 10u && trl < 0xffu) gTurboMax = trl;
        }
    }
    gCstTablePtr = patcher.solveSymbol(KernelPatcher::KernelID, "_xcpm_cstate_table");
    patcher.clearError();
    const mach_vm_address_t base = patcher.solveSymbol(KernelPatcher::KernelID, "_xcpm_enable_pstate_ctrs");
    patcher.clearError();
    if (!base) gRoute = 2;
    else if (const mach_vm_address_t site = findSite(base)) {
        const bool known = gMergeWant && gHasHwpPkg && gTurboMax &&
            FlmhLocal::matches(reinterpret_cast<const uint8_t *>(site), kScan - gRouteOff, gRouteOff);
        // A long jump would overwrite the RIP-relative instruction at site + 8.
        KernelPatcher::RouteRequest request {nullptr, flmhSetReq, gOrgSetReq};
        request.from = site;
        const bool routed = patcher.routeMultipleShort(KernelPatcher::KernelID, &request, 1);
        const bool clean = patcher.getError() == KernelPatcher::Error::NoError;
        if (!routed || !clean || !gOrgSetReq) {
            // Preserve any trampoline installed before a late routing error.
            patcher.clearError();
            gRoute = 4;
        } else {
            gRoute = 1;
            if (gMergeWant) gMerge = gHasHwpPkg && gTurboMax ? 3 : 2;
#if defined(__x86_64__)
            if (known) {
                // Install only after the outer verifier. Publish the resume
                // address first so even a late patcher error can pass through.
                flmhHwpContinue = site + FlmhLocal::Resume;
                KernelPatcher::RouteRequest local {nullptr, flmhHwpLocalBridge};
                local.from = site + FlmhLocal::Write;
                const bool ok = patcher.routeMultipleShort(KernelPatcher::KernelID, &local, 1) &&
                                patcher.getError() == KernelPatcher::Error::NoError;
                __atomic_store_n(&gMerge, ok ? 1 : 4, __ATOMIC_RELEASE);
                if (!ok) patcher.clearError();
            }
#endif
        }
    } else gRoute = 3;

    if (gRoute != 1) return;
    gPl1Lock = IOLockAlloc();
    gPsLock = IOLockAlloc();
    gIdleLock = IOLockAlloc();
    const uint64_t boot = mach_absolute_time();
    if (gIdleLock) {
        gIdleWindow.begin(boot, false);
        gIdleCall = thread_call_allocate(idleCheckpoint, nullptr);
        idleCheckpoint(nullptr, nullptr);
    }
    // Keep the first PC2 baseline unmodified. Every CPU picks up the new
    // policy on its next local XCPM request, even if a call allocation fails.
    if (gTurboMax) __atomic_store_n(&gOn, 1, __ATOMIC_RELEASE);
    if (thread_call_t t = thread_call_allocate_with_options(watchPowerSource, nullptr, THREAD_CALL_PRIORITY_KERNEL, 0))
        thread_call_enter1(t, t);
    else SYSLOG("flmhpm", "power source unavailable, keeping XCPM EPP");
    sysctl_register_oid(&sysctl__debug_flmhpm);
    sysctl_register_oid(&sysctl__debug_flmhpm_on);
    sysctl_register_oid(&sysctl__debug_flmhpm_epp);
    sysctl_register_oid(&sysctl__debug_flmhpm_epp_bat);
    sysctl_register_oid(&sysctl__debug_flmhpm_ac);
    sysctl_register_oid(&sysctl__debug_flmhpm_turbo_max);
    sysctl_register_oid(&sysctl__debug_flmhpm_route);
    sysctl_register_oid(&sysctl__debug_flmhpm_route_off);
    sysctl_register_oid(&sysctl__debug_flmhpm_merge);
    sysctl_register_oid(&sysctl__debug_flmhpm_merged);
    sysctl_register_oid(&sysctl__debug_flmhpm_unchanged);
    sysctl_register_oid(&sysctl__debug_flmhpm_native_writes);
    sysctl_register_oid(&sysctl__debug_flmhpm_rescaled);
    sysctl_register_oid(&sysctl__debug_flmhpm_rescaled_xcpm);
    sysctl_register_oid(&sysctl__debug_flmhpm_rescaled_pkg);
    sysctl_register_oid(&sysctl__debug_flmhpm_highest);
    sysctl_register_oid(&sysctl__debug_flmhpm_cst);
    sysctl_register_oid(&sysctl__debug_flmhpm_idle_table);
    sysctl_register_oid(&sysctl__debug_flmhpm_hwp_caps);
    sysctl_register_oid(&sysctl__debug_flmhpm_calls);
    sysctl_register_oid(&sysctl__debug_flmhpm_percpu);
    sysctl_register_oid(&sysctl__debug_flmhpm_percpu_reset);
    sysctl_register_oid(&sysctl__debug_flmhpm_skip_nohwp);
    sysctl_register_oid(&sysctl__debug_flmhpm_skip_pkg);
    sysctl_register_oid(&sysctl__debug_flmhpm_skip_nothigher);
    sysctl_register_oid(&sysctl__debug_flmhpm_last_pm_enable);
    sysctl_register_oid(&sysctl__debug_flmhpm_last_req);
    sysctl_register_oid(&sysctl__debug_flmhpm_last_cap);
    sysctl_register_oid(&sysctl__debug_flmhpm_last_pkg_req);
    sysctl_register_oid(&sysctl__debug_flmhpm_pkg_temp);
    sysctl_register_oid(&sysctl__debug_flmhpm_tjmax);
    sysctl_register_oid(&sysctl__debug_flmhpm_msr_pl1);
    sysctl_register_oid(&sysctl__debug_flmhpm_msr_pl_info);
    sysctl_register_oid(&sysctl__debug_flmhpm_cstate_info);
    sysctl_register_oid(&sysctl__debug_flmhpm_idle_diag);
    sysctl_register_oid(&sysctl__debug_flmhpm_smc);
    sysctl_register_oid(&sysctl__debug_flmhpm_kbd);

    if (thread_call_t t = thread_call_allocate_with_options(applyPackageProfile, nullptr, THREAD_CALL_PRIORITY_KERNEL, 0))
        thread_call_enter1_delayed(t, t, FlmhIdle::Timeline::packageDeadline(boot));
    else SYSLOG("flmhpm", "package profile and 20 s checkpoint unavailable");
    SYSLOG("flmhpm", "route %d (+0x%llx), HWP %d pkg %d, rescale %d, idle table %s; package checkpoint at 20 s",
           gRoute, gRouteOff, gHasHwp, gHasHwpPkg, __atomic_load_n(&gOn, __ATOMIC_RELAXED),
           gCstTablePtr ? "found" : "missing");
}

static void pluginStart()
{
    if (!checkKernelArgument("-flmhpm")) { SYSLOG("flmhpm", "inactive (add -flmhpm)"); return; }
    int v = -1;
    gMergeWant = PE_parse_boot_argn("flmhpmmerge", &v, sizeof(v)) && v == 1;
    v = -1;
    if (PE_parse_boot_argn("flmhpmepp", &v, sizeof(v)) && v >= 0 && v <= 255) gEpp = v;
    v = -1;
    if (PE_parse_boot_argn("flmhpmeppbat", &v, sizeof(v)) && v >= 0 && v <= 255) gEppBat = v;
    v = 0;
    if (PE_parse_boot_argn("flmhpmcst", &v, sizeof(v))) gCstWant = v != 0;
    v = 0;
    if (PE_parse_boot_argn("flmhpmpl1", &v, sizeof(v)) && v >= (int)kPl1MinW && v <= (int)kPl1MaxW) gPl1Boot = v;
    lilu.onPatcherLoadForce(onPatcherLoad);
}

static const char *bootargOff[] = {"-flmhpmoff"};
static const char *bootargDebug[] = {"-flmhpmdbg"};
static const char *bootargBeta[] = {"-flmhpmbeta"};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal,
    bootargOff, arrsize(bootargOff),
    bootargDebug, arrsize(bootargDebug),
    bootargBeta, arrsize(bootargBeta),
    KernelVersion::Tahoe, KernelVersion::Tahoe,
    pluginStart
};

// The kernel (and OpenCore's injector) only take a kext with a _kmod_info symbol; Xcode generates it, this build does not.
extern "C" kern_return_t FLMHPlatform_kern_start(kmod_info_t *, void *);
extern "C" kern_return_t FLMHPlatform_kern_stop(kmod_info_t *, void *);
extern "C" { KMOD_EXPLICIT_DECL(com.flmh.FLMHPlatform, "1.0.0", FLMHPlatform_kern_start, FLMHPlatform_kern_stop) }
