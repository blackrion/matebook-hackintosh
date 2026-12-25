#include "cpu_guard.h"
#include "FLMHSmcSensors.hpp"
#include "smc_telemetry.h"
#include "kbd_hid.h"
#include <IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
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
static WakeGrace gWakeGrace {};
static uint32_t gGtRaw;
static int gTjmax;
static uint64_t gLastFanNs;
enum : uint32_t { kPollIdle = 0, kPollArmed = 1, kPollSleeping = 2, kPollStopped = 3 };
static volatile uint32_t gPollState = kPollStopped;
static volatile uint64_t gReadSeq = 0;
static uint64_t gSampleGen = 0;

static thread_call_t gPollCall = nullptr;

static IOMemoryMap *gMchMap = nullptr;
static EnergyBaseline gPkg, gIa, gGt;
static uint64_t gMchbar = 0;
static FLMHSmcSensors *gSelf = nullptr;
static bool gPluginBuilt = false;
static bool gVsmcSubmitted = false;
static bool gBatterySubmitted = false;
static void setupPlugin();
static void setupBatteryPlugin();
extern bool flmhReadBattery(uint64_t &dk);
extern struct sysctl_oid_list sysctl__debug_flmhpm_children;

static uint64_t smcNowNs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
static uint32_t readMsr(uint32_t msr, bool *ok = nullptr) {
    uint32_t lo = 0, hi = 0;
    const bool good = rdmsr_carefully(msr, &lo, &hi) == 0;
    if (ok) *ok = good;
    return good ? lo : 0;
}

static bool mapMchbar() {
    if (__atomic_load_n(&gMchMap, __ATOMIC_ACQUIRE)) return true;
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
    IOMemoryMap *map = desc->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
    desc->release();
    if (!map) return false;
    __atomic_store_n(&gMchMap, map, __ATOMIC_RELEASE);
    __atomic_store_n(&gMchbar, mb, __ATOMIC_RELEASE);
    return true;
}

static uint32_t readGtRaw() {
    IOMemoryMap *map = __atomic_load_n(&gMchMap, __ATOMIC_ACQUIRE);
    if (!map && !mapMchbar()) return 0;
    map = __atomic_load_n(&gMchMap, __ATOMIC_ACQUIRE);
    if (!map) return 0;
    volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    return p[kGtThermOffset / 4];
}

// Non-blocking, lockless live hardware reads safe under VirtualSMC's IOSimpleLock.
// Never map MCHBAR, never allocate, never touch ACPI/WMI, and never mutate gCache.
static bool samplePkgTempFast(uint32_t *out) {
    bool okTarget = false, okTherm = false;
    const uint64_t target = (uint64_t)readMsr(kTempTarget, &okTarget);
    const uint64_t therm = (uint64_t)readMsr(kPkgTherm, &okTherm);
    if (!okTarget || !okTherm) return false;
    int pkgValid = 0, tj = 0;
    const int temp = flmh_smc_cpu_temp(therm, target, &pkgValid, &tj);
    if (!pkgValid || temp < 0) return false;
    *out = uint32_t(temp);
    return true;
}

static bool sampleGtTempFast(uint32_t *out) {
    IOMemoryMap *map = __atomic_load_n(&gMchMap, __ATOMIC_ACQUIRE);
    const int tj = __atomic_load_n(&gTjmax, __ATOMIC_ACQUIRE);
    if (!map || tj <= 0) return false;
    volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    const uint32_t raw = p[kGtThermOffset / 4];
    int gtValid = 0;
    const int temp = flmh_smc_gt_temp(raw, tj, &gtValid);
    if (!gtValid || temp < 0) return false;
    *out = uint32_t(temp);
    return true;
}

static void armPoll(uint64_t now) {
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping) return;
    // Record wake timestamp before Idle->Armed CAS so concurrent readers in the same
    // SMC sweep observe the bounded grace window without racing on wakeNs.
    gWakeGrace.noteWakeIfUnset(now);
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

extern kbd::Reply flmhKeyboard(bool, int);
static kbd::Controller gKbd {};
static bool gKbdSubmitted;
static uint64_t gMerged;
static void setupKeyboardPlugin();
static IOLock *gSnapshotLock;
struct KeyboardSnapshot {
    int hw = -1, status = -1;
    kbd::Error error = kbd::Unprobed;
    uint32_t applied = 0, reads = 0, writes = 0, mismatches = 0;
    uint64_t stamp = 0;
};
static KeyboardSnapshot gSnapshot;
// Never hold this lock over ACPI or in a VirtualSMC callback.
static void publishKeyboard() {
    IOLockLock(gSnapshotLock);
    gSnapshot = {gKbd.hw, gKbd.status, gKbd.error, gKbd.applied, gKbd.reads,
                 gKbd.writes, gKbd.mismatches, gKbd.stamp};
    IOLockUnlock(gSnapshotLock);
}
static void kickKeyboard() {
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping) return;
    // An armed call may already be delayed for the next RAPL sample.
    gWakeGrace.noteWakeIfUnset(smcNowNs());
    uint32_t expected = kPollIdle;
    if (__atomic_compare_exchange_n(&gPollState, &expected, kPollArmed, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ||
        expected == kPollArmed)
        thread_call_enter(__atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE));
}

static bool requestKeyboard(uint16_t value, uint64_t ticket) {
    bool merged = false;
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping ||
        !gKbd.inbox.request(value, merged, ticket)) return false;
    if (merged) __atomic_fetch_add(&gMerged, 1, __ATOMIC_RELAXED);
    kickKeyboard();
    return true;
}

static uint32_t gHidAttached, gHidSets, gHidGets, gHidBad, gHidLast;

class FLMHKeyboardHID final : public IOHIDDevice {
    OSDeclareDefaultStructors(FLMHKeyboardHID)
    static IOReturn badReport() {
        __atomic_fetch_add(&gHidBad, 1, __ATOMIC_RELAXED);
        return kIOReturnBadArgument;
    }
public:
    OSString *newProductString() const override { return OSString::withCString("FLMH Keyboard Backlight"); }
    OSString *newTransportString() const override { return OSString::withCString("ACPI"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x05ac, 32); }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(0xff00, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(15, 32); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(kbd::hid::descriptor, sizeof(kbd::hid::descriptor), kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    using IOHIDDevice::setReport;
    using IOHIDDevice::getReport;
    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        const auto ticket = gKbd.inbox.load();
        uint8_t bytes[kbd::hid::size];
        uint16_t level, fade;
        if (!report || !kbd::hid::validSet(type, options, report->getLength()) ||
            report->readBytes(0, bytes, sizeof(bytes)) != sizeof(bytes) ||
            !kbd::hid::decode(bytes, sizeof(bytes), level, fade)) return badReport();
        if (isInactive() || !requestKeyboard(level, ticket)) return kIOReturnNotReady;
        // The EC has discrete steps. Keep fade as metadata, never schedule a ramp.
        __atomic_store_n(&gHidLast, (uint32_t(fade) << 16) | level, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gHidSets, 1, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }
    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (!report) return badReport();
        const auto capacity = report->getLength();
        if (!kbd::hid::validGet(type, options, capacity)) return badReport();
        uint8_t bytes[kbd::hid::size];
        const auto ticket = gKbd.inbox.load();
        const uint16_t fade = __atomic_load_n(&gHidLast, __ATOMIC_ACQUIRE) >> 16;
        if (isInactive() || __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping ||
            !kbd::hid::encode(ticket, fade, bytes, sizeof(bytes))) return kIOReturnNotReady;
        if (report->writeBytes(0, bytes, sizeof(bytes)) != sizeof(bytes)) return badReport();
        // IOHIDLibUserClient returns the descriptor length to the caller.
        if (capacity > sizeof(bytes)) {
            if (auto *buffer = OSDynamicCast(IOBufferMemoryDescriptor, report))
                buffer->setLength(sizeof(bytes));
        }
        __atomic_fetch_add(&gHidGets, 1, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }
    void stop(IOService *provider) override {
        __atomic_store_n(&gHidAttached, 0, __ATOMIC_RELEASE);
        IOHIDDevice::stop(provider);
    }
};
OSDefineMetaClassAndStructors(FLMHKeyboardHID, IOHIDDevice)

// Owned by the serial worker until stop joins it. IOHIDDevice::start
// registers the service. IOKit owns stop/detach after successful start.
static FLMHKeyboardHID *gKeyboardHID;
static void setupKeyboardHID() {
    if (gKeyboardHID || __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping) return;
    auto *device = new FLMHKeyboardHID;
    if (!device) return;
    if (device->init() && device->setProperty("Built-In", kOSBooleanTrue) &&
        device->setProperty("KeyboardUniqueID", 1ULL, 64) && device->attach(gSelf)) {
        if (device->start(gSelf)) {
            gKeyboardHID = device;
            __atomic_store_n(&gHidAttached, 1, __ATOMIC_RELEASE);
            return;
        }
        device->detach(gSelf);
    }
    device->release();
}

static bool pollPower(uint32_t msr, EnergyBaseline &base, Domain d, uint64_t now, uint32_t shift) {
    bool ok = false;
    const uint32_t counter = readMsr(msr, &ok);
    base.update(gCache, d, now, ok, counter, shift);
    return gCache.read(d, now).state == Pending;
}

static uint64_t gLastActiveSeq, gLastActiveNs;
static uint64_t sampleSensors(bool refresh) {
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
    const uint64_t now = smcNowNs();
    bool pending = pollPower(kPkgEnergy, gPkg, PkgPower, now, shift);
    pending |= pollPower(kIaEnergy, gIa, IaPower, now, shift);
    pending |= pollPower(kGtEnergy, gGt, GtPower, now, shift);
    gCache.publish(PkgTemp, now, uint32_t(pkgTemp), pkgTemp >= 0 ? Valid : Failed);
    gCache.publish(GtTemp, now, uint32_t(gtTemp), gtValid ? Valid : Failed);
    __atomic_store_n(&gGtRaw, raw, __ATOMIC_RELEASE);
    __atomic_store_n(&gTjmax, tj, __ATOMIC_RELEASE);
    if (!gPluginBuilt) setupPlugin();
    if (refresh) {
        uint32_t f0 = 0, f1 = 0;
        const uint32_t mask = flmhReadWmiFans(&f0, &f1);
        gCache.publish(Fan0, now, f0, mask & 1 ? Valid : Failed);
        gCache.publish(Fan1, now, f1, mask & 2 ? Valid : Failed);
        gLastFanNs = now;
        uint64_t dk = 0;
        const bool owned = flmhReadBattery(dk);
        publishBattery(gCache, now, owned ? dk : 0);
        if (owned) setupBatteryPlugin();
    }

    const uint64_t seen = __atomic_load_n(&gReadSeq, __ATOMIC_ACQUIRE);
    if (!gLastActiveNs || seen != gLastActiveSeq) {
        gLastActiveSeq = seen;
        gLastActiveNs = now;
    }
    gFollowup.finish(now, pending, now - gLastActiveNs < 5000000000ULL);
    return seen;
}

static void pollSensorsOnce() {
    const uint64_t now = smcNowNs();
    const bool due = gFollowup.due(now);
    const bool refresh = due && fanRefreshDue(gLastFanNs, now);
    gKbd.poll(refresh, flmhKeyboard, smcNowNs);
    publishKeyboard();
    if (gKbd.available) {
        setupKeyboardPlugin();
        setupKeyboardHID();
    }
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) != kPollArmed) return;
    // Early LKSB kicks must not consume the pending RAPL baseline retry.
    const uint64_t seen = due ? sampleSensors(refresh) : 0;
    if (due) {
        IOLockLock(gSnapshotLock);
        ++gSampleGen;
        IOLockWakeup(gSnapshotLock, &gSampleGen, false);
        IOLockUnlock(gSnapshotLock);
    }
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) != kPollArmed) return;
    thread_call_t call = __atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE);
    if (!call) return;
    if (gFollowup.deadlineNs) {
        uint64_t deadline = 0;
        nanoseconds_to_absolutetime(gFollowup.deadlineNs, &deadline);
        thread_call_enter_delayed(call, deadline);
    } else {
        gWakeGrace.reset();
        uint32_t expected = kPollArmed;
        if (__atomic_compare_exchange_n(&gPollState, &expected, kPollIdle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&gReadSeq, __ATOMIC_ACQUIRE) != seen) {
            armPoll(smcNowNs());
        }
        IOLockLock(gSnapshotLock);
        IOLockWakeup(gSnapshotLock, &gSampleGen, false);
        IOLockUnlock(gSnapshotLock);
    }
    // A concurrent immediate kick could have been superseded by the
    // delayed rearm above, or arrived during the transition to idle.
    if (gKbd.inbox.load() & kbd::Mailbox::Dirty) kickKeyboard();
}

// ONCE serializes callbacks. Pair admission and completion under the existing
// snapshot lock, never holding it over HID registration, ACPI or SMC calls.
// Tahoe exports thread_call_cancel_wait only via the private KPI.
static bool gPollRunning;
static void pollSensors(thread_call_param_t, thread_call_param_t) {
    IOLockLock(gSnapshotLock);
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) != kPollArmed) {
        IOLockUnlock(gSnapshotLock);
        return;
    }
    gPollRunning = true;
    IOLockUnlock(gSnapshotLock);
    pollSensorsOnce();
    IOLockLock(gSnapshotLock);
    gPollRunning = false;
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping)
        IOLockWakeup(gSnapshotLock, &gPollRunning, false);
    IOLockUnlock(gSnapshotLock);
}

// PM closes admission before draining. A dequeued callback that has not yet
// entered the gate cannot touch the controller until a new wake arms it.
static void drainPollCall(thread_call_t call) {
    if (!call) return;
    thread_call_cancel(call);
    IOLockLock(gSnapshotLock);
    while (gPollRunning)
        IOLockSleep(gSnapshotLock, &gPollRunning, THREAD_UNINT);
    IOLockUnlock(gSnapshotLock);
    thread_call_cancel(call); // discard any delayed rearm from the joined worker
}

enum class Format { Temp, Battery, Sp87, Sp96, Watts, Rpm, FanCount, Left, Right };

class FLMHSensorValue : public VirtualSMCValue {
    Domain domain;
    Format format;
public:
    FLMHSensorValue(Domain d, Format f) : domain(d), format(f) {}
    SMC_RESULT readAccess() override {
        uint8_t out[16] = {};
        if (size > sizeof(out)) return SmcBadParameter;
        const uint64_t now = smcNowNs();
        uint32_t value = 0;
        bool valid = true;
        if (domain != Count) {
            if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping)
                return SmcDeviceAccessError;
            const Sample sample = gCache.read(domain, now);
            __atomic_fetch_add(&gReadSeq, 1, __ATOMIC_RELEASE);
            armPoll(now);
            if (sample.valid()) {
                value = sample.value;
            } else if (domain == PkgTemp) {
                valid = samplePkgTempFast(&value);
            } else if (domain == GtTemp) {
                valid = sampleGtTempFast(&value);
            } else if (gWakeGrace.allowStale(sample, now, true)) {
                value = sample.value;
            } else {
                valid = false;
            }
        } else {
            __atomic_fetch_add(&gReadSeq, 1, __ATOMIC_RELEASE);
            armPoll(now);
        }
        if (!valid) return SmcDeviceAccessError;
        switch (format) {
            case Format::Temp: { uint16_t v = flmh_smc_be16(uint16_t(flmh_smc_sp78(int(value)))); memcpy(out, &v, 2); break; }
            case Format::Battery: { uint16_t v = flmh_smc_be16(flmh_smc_battery_sp78(value)); memcpy(out, &v, 2); break; }
            case Format::Sp87: { uint16_t v = flmh_smc_be16(flmh_smc_sp87(int32_t(value))); memcpy(out, &v, 2); break; }
            case Format::Sp96: { uint16_t v = flmh_smc_be16(uint16_t(flmh_smc_sp96(value))); memcpy(out, &v, 2); break; }
            case Format::Watts: { uint32_t v = flmh_smc_flt_mw(value); memcpy(out, &v, 4); break; }
            case Format::Rpm: { uint32_t v = flmh_smc_flt_u32(value); memcpy(out, &v, 4); break; }
            case Format::FanCount: out[0] = 2; break;
            case Format::Left: out[0] = 1; memcpy(out + 4, "Left Fan", 8); break;
            case Format::Right: out[0] = 1; memcpy(out + 4, "Right Fan", 9); break;
        }
        memcpy(data, out, size);
        return SmcSuccess;
    }
};

static VirtualSMCAPI::Plugin gPlugin {"FLMHSmcSensors", parseModuleVersion("1.0.0"), VirtualSMCAPI::Version, {}, {}};
static IONotifier *gVsmcNotifier = nullptr;
static SMC_KEY key4(const char *p) { return SMC_MAKE_KEY(p[0], p[1], p[2], p[3]); }
static bool addKey(const char *name, Domain domain, Format format, VirtualSMCAPI::Plugin &plugin = gPlugin) {
    uint32_t type;
    SMC_DATA_SIZE len;
    switch (format) {
        case Format::Temp: case Format::Battery: type = SmcKeyTypeSp78; len = 2; break;
        case Format::Sp87: type = SmcKeyTypeSp87; len = 2; break;
        case Format::Sp96: type = SmcKeyTypeSp96; len = 2; break;
        case Format::Watts: case Format::Rpm: type = SmcKeyTypeFloat; len = 4; break;
        case Format::FanCount: type = SmcKeyTypeUint8; len = 1; break;
        case Format::Left: case Format::Right: type = SmcKeyTypeFds; len = 16; break;
    }
    auto *v = new FLMHSensorValue(domain, format);
    uint8_t zero[16] = {};
    if (!v || !v->init(zero, len, type, SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_ATOMIC)) { delete v; return false; }
    return VirtualSMCAPI::addKey(key4(name), plugin.data, v);
}
static VirtualSMCAPI::Plugin gKbdPlugin {"FLMHKeyboard", parseModuleVersion("1.0.0"), VirtualSMCAPI::Version, {}, {}};
static bool vsmcNotify(void *target, void *, IOService *vsmc, IONotifier *) {
    auto *plugin = static_cast<VirtualSMCAPI::Plugin *>(target);
    if (!plugin || !gSelf || !vsmc) return false;
    const bool submitted = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, gSelf, plugin, nullptr, nullptr) == kIOReturnSuccess;
    if (submitted) __atomic_store_n(plugin == &gPlugin ? &gVsmcSubmitted : plugin == &gKbdPlugin ? &gKbdSubmitted : &gBatterySubmitted, true, __ATOMIC_RELEASE);
    return submitted;
}

class KeyboardValue : public VirtualSMCValue {
public:
    SMC_RESULT readAccess() override {
        const auto word = gKbd.inbox.load();
        if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping)
            return SmcDeviceAccessError;
        __atomic_fetch_add(&gReadSeq, 1, __ATOMIC_RELEASE);
        armPoll(smcNowNs());
        if (!(word & kbd::Mailbox::Ready)) return SmcDeviceAccessError;
        kbd::encode(kbd::Mailbox::value(word), data);
        return SmcSuccess;
    }
    SMC_RESULT update(const SMC_DATA *src) override {
        uint16_t value;
        if (!kbd::decode(src, size, value)) return SmcBadParameter;
        return requestKeyboard(value, gKbd.inbox.load()) ? SmcSuccess : SmcDeviceAccessError;
    }
};
static void setupKeyboardPlugin() {
    static IONotifier *notifier = nullptr;
    if (notifier) return;
    if (!gKbdPlugin.data.size()) {
        auto *v = new KeyboardValue;
        uint8_t initial[2];
        kbd::encode(kbd::logical(gKbd.hw), initial);
        if (!v || !v->init(initial, 2, SmcKeyTypeLkb,
            SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_ATOMIC)) {
            delete v;
            return;
        }
        if (!VirtualSMCAPI::addKey(key4("LKSB"), gKbdPlugin.data, v)) return;
    }
    notifier = VirtualSMCAPI::registerHandler(vsmcNotify, &gKbdPlugin);
}

static int sysctlKeyboard SYSCTL_HANDLER_ARGS {
    KeyboardSnapshot snap;
    if (auto *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        snap = gSnapshot;
        IOLockUnlock(lock);
    }
    const auto word = gKbd.inbox.load();
    const auto now = smcNowNs();
    const long long age = snap.stamp && now >= snap.stamp ? static_cast<long long>((now - snap.stamp) / 1000000ULL) : -1LL;
    char buf[768];
    const int n = snprintf(buf, sizeof(buf),
        "submitted=%d requested12=%d pending_seq=%u applied_seq=%u hw_level=%d hw_percent=%d "
        "last_status=%d last_error=%d read_count=%u write_count=%u coalesced_count=%llu "
        "readback_mismatch=%u age_ms=%lld sleeping=%d "
        "hid_attached=%u hid_set_count=%u hid_get_count=%u hid_last_level=%u hid_bad_report=%u",
        __atomic_load_n(&gKbdSubmitted, __ATOMIC_ACQUIRE),
        word & kbd::Mailbox::Ready ? int(kbd::Mailbox::value(word)) : -1,
        kbd::Mailbox::seq(word), snap.applied, snap.hw, kbd::percent(snap.hw),
        snap.status, int(snap.error), snap.reads, snap.writes,
        (unsigned long long)__atomic_load_n(&gMerged, __ATOMIC_RELAXED), snap.mismatches, age,
        __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) == kPollSleeping,
        __atomic_load_n(&gHidAttached, __ATOMIC_ACQUIRE),
        __atomic_load_n(&gHidSets, __ATOMIC_RELAXED),
        __atomic_load_n(&gHidGets, __ATOMIC_RELAXED),
        __atomic_load_n(&gHidLast, __ATOMIC_ACQUIRE) & 4095U,
        __atomic_load_n(&gHidBad, __ATOMIC_RELAXED));
    if (n < 0 || size_t(n) >= sizeof(buf)) return EOVERFLOW;
    return SYSCTL_OUT(req, buf, size_t(n) + 1);
}
SYSCTL_PROC(_debug_flmhpm, OID_AUTO, kbd, CTLTYPE_STRING | CTLFLAG_RD, nullptr, 0, sysctlKeyboard, "A", "Cached LKSB state");

// BAT0 may appear after the main plugin is published. Never mutate a
// submitted key array or delay CPU/GPU telemetry waiting for ACPI.
static VirtualSMCAPI::Plugin gBatteryPlugin {"FLMHBattery", parseModuleVersion("1.0.0"), VirtualSMCAPI::Version, {}, {}};
static void setupBatteryPlugin() {
    static IONotifier *notifier = nullptr;
    if (notifier) return;
    if (!gBatteryPlugin.data.size() && !addKey("TB0T", BatteryTemp, Format::Battery, gBatteryPlugin)) return;
    notifier = VirtualSMCAPI::registerHandler(vsmcNotify, &gBatteryPlugin);
}

static void setupPlugin() {
    if (gPluginBuilt) return;
    gPluginBuilt = true;
    const char *gtKeys[] = {"TCGC", "TG0D", "TG0P", "TGDD"};
    const char *pkgKeys[] = {"TC0D", "TC0E", "TC0F", "TC0P"};
    for (auto key : gtKeys) addKey(key, GtTemp, Format::Temp);
    for (auto key : pkgKeys) addKey(key, PkgTemp, Format::Temp);
    addKey("PCPG", GtPower, Format::Sp87);
    addKey("PCGC", GtPower, Format::Watts);
    addKey("PCGM", GtPower, Format::Watts);
    addKey("PC0G", GtPower, Format::Sp96);
    addKey("PG0R", GtPower, Format::Watts);
    addKey("PCPC", IaPower, Format::Sp87);
    addKey("PC0C", IaPower, Format::Sp96);
    addKey("PC0R", IaPower, Format::Watts);
    addKey("PCAM", IaPower, Format::Watts);
    addKey("PCPT", PkgPower, Format::Sp87);
    addKey("PCPR", PkgPower, Format::Sp96);
    addKey("PCTR", PkgPower, Format::Sp96);
    // WMAA 0x000802/0x010802 report actual RPM only. Do not advertise
    // unverified minimum, maximum or target speeds.
    addKey("FNum", Count, Format::FanCount);
    addKey("F0Ac", Fan0, Format::Rpm);
    addKey("F1Ac", Fan1, Format::Rpm);
    addKey("F0ID", Count, Format::Left);
    addKey("F1ID", Count, Format::Right);
    qsort(const_cast<VirtualSMCKeyValue *>(gPlugin.data.data()), gPlugin.data.size(), sizeof(VirtualSMCKeyValue), VirtualSMCKeyValue::compare);
    gVsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotify, &gPlugin);
}

static void wakeSysctlWaiters() {
    if (auto *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        IOLockWakeup(lock, &gSampleGen, false);
        IOLockUnlock(lock);
    }
}

static void syncRefreshForSysctl(uint64_t now) {
    IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping) return;
    __atomic_fetch_add(&gReadSeq, 1, __ATOMIC_RELEASE);
    if (!sysctlNeedsRefresh(gCache, now)) return;

    IOLockLock(lock);
    const uint64_t startGen = gSampleGen;
    IOLockUnlock(lock);

    const uint32_t st = __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE);
    bool shouldWait = false;
    if (st == kPollIdle) {
        if (gRefresh.request(now, true, true)) {
            armPoll(now);
            shouldWait = true;
        }
    } else if (st == kPollArmed) {
        shouldWait = true;
    }
    if (!shouldWait) return;

    uint64_t budgetAbs = 0;
    nanoseconds_to_absolutetime(kSysctlSyncBudgetNs, &budgetAbs);
    const uint64_t deadlineAbs = mach_absolute_time() + budgetAbs;
    const AbsoluteTime deadline = deadlineAbs;

    IOLockLock(lock);
    for (;;) {
        if (__atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) >= kPollSleeping) break;
        const uint64_t curNs = smcNowNs();
        if (!sysctlNeedsRefresh(gCache, curNs)) break;
        const bool advanced = gSampleGen != startGen;
        if (advanced && !sysctlHasPending(gCache, curNs)) break;
        if (advanced && __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) == kPollIdle) break;
        if (mach_absolute_time() >= deadlineAbs) break;
        if (IOLockSleepDeadline(lock, &gSampleGen, deadline, THREAD_ABORTSAFE) != THREAD_AWAKENED) break;
    }
    IOLockUnlock(lock);
}

static int sysctlSmc SYSCTL_HANDLER_ARGS {
    static const char *const names[] = {"pkg_temp", "gt_temp", "p_pkg", "p_ia", "p_gt", "fan0", "fan1", "battery_dk"};
    static_assert(sizeof(names) / sizeof(*names) == Count, "missing telemetry name");
    static const char *const states[] = {"unpolled", "hw_read_failed", "rapl_baseline_pending", "valid", "stale"};
    char b[1024];
    syncRefreshForSysctl(smcNowNs());
    const uint64_t now = smcNowNs();
    uint64_t oldest = 0;
    bool needed = false;
    const int header = snprintf(b, sizeof(b), "vsmc=%d mchbar=0x%llx gt_raw=0x%x tjmax=%dC",
        __atomic_load_n(&gVsmcSubmitted, __ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&gMchbar, __ATOMIC_ACQUIRE),
        __atomic_load_n(&gGtRaw, __ATOMIC_ACQUIRE), __atomic_load_n(&gTjmax, __ATOMIC_ACQUIRE));
    if (header < 0) return EOVERFLOW;
    size_t length = size_t(header);
    for (unsigned i = 0; i < Count; ++i) {
        const Sample s = gCache.read(Domain(i), now);
        // Preserve the legacy seven-domain age summary.
        if (i != BatteryTemp && s.ageMs > oldest) oldest = s.ageMs;
        needed |= !s.valid() || s.ageMs > kFreshMaxAgeMs;
        if (length >= sizeof(b)) return EOVERFLOW;
        const int written = snprintf(b + length, sizeof(b) - length,
            " %s=%d%s %s_state=%s %s_age_ms=%llu", names[i], s.valid() ? int(s.value) : -1,
            i >= PkgPower && i <= GtPower ? "mW" : "", names[i], states[s.state],
            names[i], (unsigned long long)s.ageMs);
        if (written < 0) return EOVERFLOW;
        length += size_t(written);
    }
    // Fallback kick if the bounded sync wait timed out or rate-limited while still idle.
    if (gRefresh.request(now, __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE) == kPollIdle, needed))
        armPoll(now);
    if (length >= sizeof(b)) return EOVERFLOW;
    const int written = snprintf(b + length, sizeof(b) - length, " tb0t_submitted=%d age_ms=%llu",
        __atomic_load_n(&gBatterySubmitted, __ATOMIC_ACQUIRE), (unsigned long long)oldest);
    if (written < 0) return EOVERFLOW;
    length += size_t(written);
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
    auto *lock = IOLockAlloc();
    if (!lock) { thread_call_free(call); gSelf = nullptr; this->release(); return false; }
    __atomic_store_n(&gSnapshotLock, lock, __ATOMIC_RELEASE);
    __atomic_store_n(&gPollCall, call, __ATOMIC_RELEASE);
    PMinit(); provider->joinPMtree(this);
    static IOPMPowerState states[2] = {{1,0,0,0,0,0,0,0,0,0}, {1,IOPMDeviceUsable,0,0,0,0,0,0,0,0}};
    __atomic_store_n(&gPollState, kPollIdle, __ATOMIC_RELEASE);
    registerPowerDriver(this, states, 2);
    armPoll(smcNowNs());
    return true;
}
void FLMHSmcSensors::stop(IOService *provider) {
    __atomic_store_n(&gPollState, kPollStopped, __ATOMIC_RELEASE);
    wakeSysctlWaiters();
    thread_call_t call = __atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE);
    drainPollCall(call);
    if (gKeyboardHID) {
        if (!gKeyboardHID->isInactive()) gKeyboardHID->terminate();
        gKeyboardHID->release();
        gKeyboardHID = nullptr;
    }
    gKbd.suspend();
    publishKeyboard();
    gCache.reset();
    gWakeGrace.reset();
    // Keep submitted VirtualSMC objects, gPollCall, and gMchMap resident so
    // asynchronous VirtualSMC readAccess() calls can never touch freed memory.
    if (!gPluginBuilt && gVsmcNotifier) { gVsmcNotifier->remove(); gVsmcNotifier = nullptr; }
    PMstop(); IOService::stop(provider);
}
IOReturn FLMHSmcSensors::setPowerState(unsigned long state, IOService *) {
    if (state == 0) {
        bool slept = false;
        uint32_t cur = __atomic_load_n(&gPollState, __ATOMIC_ACQUIRE);
        while (cur != kPollStopped && cur != kPollSleeping) {
            if (__atomic_compare_exchange_n(&gPollState, &cur, kPollSleeping, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                slept = true;
                break;
            }
        }
        wakeSysctlWaiters();
        drainPollCall(__atomic_load_n(&gPollCall, __ATOMIC_ACQUIRE));
        gKbd.suspend();
        publishKeyboard();
        gCache.reset();
        gWakeGrace.reset();
        __atomic_store_n(&gGtRaw, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gTjmax, 0, __ATOMIC_RELEASE);
        gRefresh.reset();
        gFollowup = {};
        gLastFanNs = 0;
        gLastActiveNs = 0;
        gPkg = gIa = gGt = {};
        if (slept) flmhPlatformPowerState(false);
    } else if (state == 1) {
        uint32_t expected = kPollSleeping;
        if (__atomic_compare_exchange_n(&gPollState, &expected, kPollIdle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            flmhPlatformPowerState(true);
            armPoll(smcNowNs());
        }
    }
    return IOPMAckImplied;
}
