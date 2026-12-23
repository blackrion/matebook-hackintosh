#include "cpu_guard.h"
#include "FLMHSmcSensors.hpp"
#include "smc_telemetry.h"
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread_call.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <VirtualSMCSDK/kern_vsmcapi.hpp>
#include <VirtualSMCSDK/AppleSmc.h>

extern "C" uint32_t flmhReadWmiFans(uint32_t *, uint32_t *);
extern "C" int rdmsr_carefully(uint32_t, uint32_t *, uint32_t *);

static constexpr uint32_t kPkgEnergy = 0x611, kIaEnergy = 0x639, kGtEnergy = 0x641;
static constexpr uint32_t kPkgTherm = 0x1b1, kTempTarget = 0x1a2, kRaplUnit = 0x606;
static constexpr uint32_t kGtThermOffset = 0x9c0;

using namespace telemetry;
static Cache gCache {};
static Refresh gRefresh {};
static Followup gFollowup {};
static uint32_t gGtRaw;
static int gTjmax;
static uint64_t gLastFanNs;
enum : uint32_t { kPollIdle = 0, kPollArmed = 1, kPollSleeping = 2, kPollStopped = 3 };
static volatile uint32_t gPollState = kPollStopped;
static volatile uint64_t gReadSeq = 0;

static thread_call_t gPollCall = nullptr;

static void drainPollCall(thread_call_t call) {
    if (!call) return;
    // Always run at least two cancel_wait passes: the first joins any running
    // pollSensors(), and subsequent passes clear any delayed reschedule that
    // pollSensors() queued right before observing the state transition.
    (void)thread_call_cancel_wait(call);
    for (int i = 0; i < 8; ++i) {
        if (!thread_call_cancel_wait(call))
            break;
    }
}
static IOMemoryMap *gMchMap = nullptr;
static EnergyBaseline gPkg, gIa, gGt;
static uint64_t gMchbar = 0;
static FLMHSmcSensors *gSelf = nullptr;
static bool gPluginBuilt = false;
static bool gVsmcSubmitted = false;
static void setupPlugin();
extern struct sysctl_oid_list sysctl__debug_flmhpm_children;

static uint64_t smcNowNs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
static uint32_t readMsr(uint32_t msr, bool *ok = nullptr) {
    uint32_t lo = 0, hi = 0;
    const bool good = rdmsr_carefully(msr, &lo, &hi) == 0;
    if (ok) *ok = good;
    return good ? lo : 0;
}

static bool mapMchbar() {
    if (gMchMap) return true;
    OSDictionary *matching = IOService::serviceMatching("IOPCIDevice");
    if (!matching) return false;
    OSIterator *it = IOService::getMatchingServices(matching);
    matching->release();
    if (!it) return false;
    IOPCIDevice *found = nullptr;
    while (IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, it->getNextObject())) {
        auto *dev = OSDynamicCast(IOPCIDevice, entry);
        if (!dev || dev->configRead16(0) != 0x8086) continue;
        if (dev->getBusNumber() != 0 || dev->getDeviceNumber() != 0 || dev->getFunctionNumber() != 0) continue;
        found = dev;
        found->retain();
        break;
    }
    it->release();
    if (!found) return false;
    const uint64_t mb = ((uint64_t)found->configRead32(0x4c) << 32) | found->configRead32(0x48);
    found->release();
    if (!(mb & 1ULL) || !(mb & ~0x7fffULL)) return false;
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress((mb & ~0x7fffULL) + 0x5000, 0x1000, kIODirectionIn);
    if (!desc) return false;
    gMchMap = desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
    desc->release();
    if (!gMchMap) return false;
    __atomic_store_n(&gMchbar, mb, __ATOMIC_RELEASE);
    return true;
}

static uint32_t readGtRaw() {
    if (!gMchMap && !mapMchbar()) return 0;
    volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(gMchMap->getVirtualAddress());
    return p[kGtThermOffset / 4];
}

static void armPoll() {
    // The thread call is permanent. A reader preempted after the CAS may
    // enqueue after PM drains. pollSensors checks Armed before any access,
    // so a late entry cannot sample during sleep/stop. Never spin in PM
    // waiting for a preempted sysctl reader.
    uint32_t expected = kPollIdle;
    if (__atomic_compare_exchange_n(&gPollState, &expected, kPollArmed, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (thread_call_t call = __atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE))
            thread_call_enter(call);
    }
}

static bool pollPower(uint32_t msr, EnergyBaseline &base, Domain d, uint64_t now, uint32_t shift) {
    bool ok = false;
    const uint32_t counter = readMsr(msr, &ok);
    base.update(gCache, d, now, ok, counter, shift);
    return gCache.read(d, now).state == Pending;
}

static void pollSensors(thread_call_param_t, thread_call_param_t) {
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) != kPollArmed) return;
    const uint64_t now = smcNowNs();
    static uint64_t gLastActiveSeq = 0, gLastActiveNs = 0;
    bool okTarget = false, okTherm = false;
    const uint64_t target = ((uint64_t)readMsr(kTempTarget, &okTarget));
    const uint64_t therm = ((uint64_t)readMsr(kPkgTherm, &okTherm));
    int pkgValid = 0, tj = 0;
    int pkgTemp = -1;
    if (okTarget) {
        const int temp = flmh_smc_cpu_temp(therm, target, &pkgValid, &tj);
        if (okTherm && pkgValid) pkgTemp = temp;
    }
    const uint32_t raw = readGtRaw();
    int gtValid = 0;
    const int gtTemp = flmh_smc_gt_temp(raw, tj, &gtValid);

    const uint32_t shift = (readMsr(kRaplUnit) >> 8) & 0x1fu;
    bool pending = pollPower(kPkgEnergy, gPkg, PkgPower, now, shift);
    pending |= pollPower(kIaEnergy, gIa, IaPower, now, shift);
    pending |= pollPower(kGtEnergy, gGt, GtPower, now, shift);
    gCache.publish(PkgTemp, now, pkgTemp, pkgTemp >= 0 ? Valid : Failed);
    gCache.publish(GtTemp, now, gtTemp, gtValid ? Valid : Failed);
    __atomic_store_n(&gGtRaw, raw, __ATOMIC_RELEASE);
    __atomic_store_n(&gTjmax, tj, __ATOMIC_RELEASE);
    if (!gLastFanNs || now - gLastFanNs >= 2000000000ULL) {
        uint32_t f0 = 0, f1 = 0;
        const uint32_t mask = flmhReadWmiFans(&f0, &f1);
        gCache.publish(Fan0, now, f0, mask & 1 ? Valid : Failed);
        gCache.publish(Fan1, now, f1, mask & 2 ? Valid : Failed);
        gLastFanNs = now;
    }
    if (!gPluginBuilt) setupPlugin();

    const uint64_t seen = __atomic_load_n(&gReadSeq, __ATOMIC_ACQUIRE);
    if (!gLastActiveNs || seen != gLastActiveSeq) {
        gLastActiveSeq = seen;
        gLastActiveNs = now;
    }
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) != kPollArmed) return;
    thread_call_t call = __atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE);
    if (!call) return;
    // One follow-up for a new RAPL baseline, never extend the consumer lease.
    if (gFollowup.schedule(pending) || (gLastActiveNs && now - gLastActiveNs < 5000000000ULL)) {
        uint64_t deadline = 0; clock_interval_to_deadline(1000, kMillisecondScale, &deadline);
        if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) == kPollArmed)
            thread_call_enter_delayed(call, deadline);
    } else {
        uint32_t expected = kPollArmed;
        if (__atomic_compare_exchange_n(&gPollState, &expected, kPollIdle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&gReadSeq, __ATOMIC_ACQUIRE) != seen) {
            expected = kPollIdle;
            if (__atomic_compare_exchange_n(&gPollState, &expected, kPollArmed, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                thread_call_enter(call);
        }
    }
}

class FLMHSensorValue : public VirtualSMCValue {
    uint8_t _kind;
public:
    explicit FLMHSensorValue(uint8_t kind) : _kind(kind) {}
    SMC_RESULT readAccess() override {
        uint8_t out[16] = {};
        if (size > sizeof(out)) return SmcBadParameter;
        static constexpr Domain keys[] = {GtTemp, PkgTemp, GtPower, PkgPower, IaPower,
            Fan0, Fan1, Count, Count, Count, Count, Count, GtPower, IaPower, PkgPower};
        if (_kind >= sizeof(keys) / sizeof(keys[0])) return SmcBadParameter;
        const Domain d = keys[_kind];
        const Sample sample = d == Count ? Sample{} : gCache.read(d, smcNowNs());
        const bool invalid = d != Count && !sample.valid();
        switch (_kind) {
            case 0: { uint16_t v = flmh_smc_be16(flmh_smc_sp78(sample.value)); memcpy(out, &v, 2); break; }
            case 1: { uint16_t v = flmh_smc_be16(flmh_smc_sp78(sample.value)); memcpy(out, &v, 2); break; }
            case 2: { uint16_t v = flmh_smc_be16(flmh_smc_sp96(sample.value)); memcpy(out, &v, 2); break; }
            case 3: { uint16_t v = flmh_smc_be16(flmh_smc_sp96(sample.value)); memcpy(out, &v, 2); break; }
            case 4: { uint16_t v = flmh_smc_be16(flmh_smc_sp96(sample.value)); memcpy(out, &v, 2); break; }
            case 12: { uint32_t v = flmh_smc_flt_mw(sample.value); memcpy(out, &v, 4); break; }
            case 13: { uint32_t v = flmh_smc_flt_mw(sample.value); memcpy(out, &v, 4); break; }
            case 14: { uint32_t v = flmh_smc_flt_mw(sample.value); memcpy(out, &v, 4); break; }
            case 5: { uint32_t v = flmh_smc_flt_u32(sample.value); memcpy(out, &v, 4); break; }
            case 6: { uint32_t v = flmh_smc_flt_u32(sample.value); memcpy(out, &v, 4); break; }
            case 7: out[0] = 2; break;
            case 8: { uint32_t v = flmh_smc_flt_u32(0); memcpy(out, &v, 4); break; }
            case 9: { uint32_t v = flmh_smc_flt_u32(5500); memcpy(out, &v, 4); break; }
            case 10: { const uint8_t v[16] = {1,0,0,0,'L','e','f','t',' ','F','a','n',0,0,0,0}; memcpy(out,v,16); break; }
            case 11: { const uint8_t v[16] = {1,0,0,0,'R','i','g','h','t',' ','F','a','n',0,0,0}; memcpy(out,v,16); break; }
            default: break;
        }
        // Invalid reads still wake the poller so the key can recover.
        if (!invalid) memcpy(data, out, size);
        __atomic_fetch_add(&gReadSeq, 1, __ATOMIC_RELEASE);
        armPoll();
        return invalid ? SmcDeviceAccessError : SmcSuccess;
    }
};

static VirtualSMCAPI::Plugin gPlugin {"FLMHSmcSensors", parseModuleVersion("1.0.0"), VirtualSMCAPI::Version, {}, {}};
static IONotifier *gVsmcNotifier = nullptr;
static SMC_KEY key4(const char *p) { return SMC_MAKE_KEY(p[0], p[1], p[2], p[3]); }
static void addKey(const char *name, uint32_t type, uint8_t kind, size_t len, bool hidden = false) {
    auto *v = new FLMHSensorValue(kind);
    uint8_t zero[16] = {};
    if (!v || !v->init(zero, (SMC_DATA_SIZE)len, type, SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_ATOMIC)) { delete v; return; }
    VirtualSMCAPI::addKey(key4(name), hidden ? gPlugin.dataHidden : gPlugin.data, v);
}
static bool vsmcNotify(void *target, void *, IOService *vsmc, IONotifier *) {
    auto *self = static_cast<FLMHSmcSensors *>(target);
    if (!self || !vsmc) return false;
    const bool submitted = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, self, &gPlugin, nullptr, nullptr) == kIOReturnSuccess;
    if (submitted) __atomic_store_n(&gVsmcSubmitted, true, __ATOMIC_RELEASE);
    return submitted;
}
static void setupPlugin() {
    if (gPluginBuilt) return;
    gPluginBuilt = true;
    addKey("TCGC", SmcKeyTypeSp78, 0, 2); addKey("TG0D", SmcKeyTypeSp78, 0, 2); addKey("TG0P", SmcKeyTypeSp78, 0, 2); addKey("TGDD", SmcKeyTypeSp78, 0, 2);
    addKey("TC0D", SmcKeyTypeSp78, 1, 2); addKey("TC0E", SmcKeyTypeSp78, 1, 2); addKey("TC0F", SmcKeyTypeSp78, 1, 2); addKey("TC0P", SmcKeyTypeSp78, 1, 2);
    addKey("PCPG", SmcKeyTypeSp96, 2, 2); addKey("PCGC", SmcKeyTypeFloat, 12, 4); addKey("PCGM", SmcKeyTypeFloat, 12, 4); addKey("PC0G", SmcKeyTypeSp96, 2, 2); addKey("PG0R", SmcKeyTypeSp96, 2, 2);
    addKey("PCPC", SmcKeyTypeSp96, 4, 2); addKey("PC0C", SmcKeyTypeSp96, 4, 2); addKey("PC0R", SmcKeyTypeSp96, 4, 2); addKey("PCAM", SmcKeyTypeFloat, 13, 4);
    addKey("PCPT", SmcKeyTypeSp96, 3, 2); addKey("PCPR", SmcKeyTypeSp96, 3, 2); addKey("PCTR", SmcKeyTypeSp96, 3, 2);
    // Both fans are fixed board hardware, even when WMI is still starting.
    addKey("FNum", SmcKeyTypeUint8, 7, 1); addKey("F0Ac", SmcKeyTypeFloat, 5, 4); addKey("F1Ac", SmcKeyTypeFloat, 6, 4);
    addKey("F0Mn", SmcKeyTypeFloat, 8, 4); addKey("F0Mx", SmcKeyTypeFloat, 9, 4); addKey("F1Mn", SmcKeyTypeFloat, 8, 4); addKey("F1Mx", SmcKeyTypeFloat, 9, 4);
    addKey("F0ID", SmcKeyTypeFds, 10, 16); addKey("F1ID", SmcKeyTypeFds, 11, 16);
    qsort(const_cast<VirtualSMCKeyValue *>(gPlugin.data.data()), gPlugin.data.size(), sizeof(VirtualSMCKeyValue), VirtualSMCKeyValue::compare);
    gVsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotify, gSelf);
}

static int sysctlSmc SYSCTL_HANDLER_ARGS {
    static const char *const names[] = {"pkg_temp", "gt_temp", "p_pkg", "p_ia", "p_gt", "fan0", "fan1"};
    static const char *const states[] = {"unpolled", "hw_read_failed", "rapl_baseline_pending", "valid", "stale"};
    char b[1024];
    const uint64_t now = smcNowNs();
    uint64_t oldest = 0;
    bool needed = false;
    size_t length = snprintf(b, sizeof(b), "vsmc=%d mchbar=0x%llx gt_raw=0x%x tjmax=%dC",
        __atomic_load_n(&gVsmcSubmitted, __ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&gMchbar, __ATOMIC_ACQUIRE),
        __atomic_load_n(&gGtRaw, __ATOMIC_ACQUIRE), __atomic_load_n(&gTjmax, __ATOMIC_ACQUIRE));
    for (unsigned i = 0; i < Count; ++i) {
        const Sample s = gCache.read(Domain(i), now);
        if (s.ageMs > oldest) oldest = s.ageMs;
        needed |= !s.valid() || s.ageMs > 2000;
        if (length >= sizeof(b)) return EOVERFLOW;
        const int written = snprintf(b + length, sizeof(b) - length,
            " %s=%d%s %s_state=%s %s_age_ms=%llu", names[i], s.valid() ? int(s.value) : -1,
            i >= PkgPower && i <= GtPower ? "mW" : "", names[i], states[s.state],
            names[i], (unsigned long long)s.ageMs);
        if (written < 0) return EOVERFLOW;
        length += written;
    }
    // Return the current snapshot immediately. Only the worker touches hardware.
    if (gRefresh.request(now, __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) == kPollIdle, needed))
        armPoll();
    if (length >= sizeof(b)) return EOVERFLOW;
    const int written = snprintf(b + length, sizeof(b) - length, " age_ms=%llu", (unsigned long long)oldest);
    if (written < 0) return EOVERFLOW;
    length += written;
    if (length >= sizeof(b)) return EOVERFLOW;
    return SYSCTL_OUT(req, b, length + 1);
}
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, smc, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, sysctlSmc, "A", "FLMH VirtualSMC sensor state");

OSDefineMetaClassAndStructors(FLMHSmcSensors, IOService)

bool FLMHSmcSensors::start(IOService *provider) {
    if (!flmh_mtl_cpu() || !checkKernelArgument("-flmhpm") || checkKernelArgument("-flmhpmoff") || checkKernelArgument("-flmhsmcoff") || gSelf || !IOService::start(provider)) return false;
    // VirtualSMC plugins are permanent for the lifetime of the kernel session
    // (VirtualSMCAPI::SubmitPlugin retains raw pointers to plugin storage and
    // VirtualSMCValue objects, and kern_stop refuses unload once started).
    this->retain();
    gSelf = this;
    thread_call_t call = thread_call_allocate_with_options(pollSensors, nullptr, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
    if (!call) { gSelf = nullptr; this->release(); return false; }
    __atomic_store_n(&gPollCall, call, __ATOMIC_RELEASE);
    PMinit(); provider->joinPMtree(this);
    static IOPMPowerState states[2] = {{1,0,0,0,0,0,0,0,0,0}, {1,IOPMDeviceUsable,0,0,0,0,0,0,0,0}};
    __atomic_store_n(&gPollState, kPollIdle, __ATOMIC_RELEASE);
    registerPowerDriver(this, states, 2);
    armPoll();
    return true;
}
void FLMHSmcSensors::stop(IOService *provider) {
    __atomic_store_n(&gPollState, kPollStopped, __ATOMIC_RELEASE);
    thread_call_t call = __atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE);
    drainPollCall(call);
    gCache.reset();
    // Keep submitted VirtualSMC objects, gPollCall, and gMchMap resident so
    // asynchronous VirtualSMC readAccess() calls can never touch freed memory.
    if (!gPluginBuilt && gVsmcNotifier) { gVsmcNotifier->remove(); gVsmcNotifier = nullptr; }
    PMstop(); IOService::stop(provider);
}
IOReturn FLMHSmcSensors::setPowerState(unsigned long state, IOService *) {
    if (state == 0) {
        uint32_t cur = __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE);
        while (cur != kPollStopped && cur != kPollSleeping) {
            if (__atomic_compare_exchange_n(&gPollState, &cur, kPollSleeping, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                break;
        }
        drainPollCall(__atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE));
        gCache.reset();
        __atomic_store_n(&gGtRaw, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gTjmax, 0, __ATOMIC_RELEASE);
        gRefresh.reset();
        gFollowup = {};
        gLastFanNs = 0;
        gPkg = gIa = gGt = {};
    } else if (state == 1) {
        uint32_t expected = kPollSleeping;
        __atomic_compare_exchange_n(&gPollState, &expected, kPollIdle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    return IOPMAckImplied;
}
