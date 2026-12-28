// SPDX-License-Identifier: MIT
#pragma once

// All fields are UInt32. Publish only complete snapshots, never edit a registry object.
struct PlatformDiag {
    enum Step : unsigned { Start=1, Power, Sleep, Wake, Keyboard, Stop, Failed };
    enum Failure : unsigned { UnknownPower=16, Temperature=32, Fan=64, KeyboardIO=128,
                              BacklightRestore=256, Startup=512, Pending=1024, Thermal=2048 };
#define FLMH_FIELDS(X) X(step) X(failure) X(wake_count) X(ac_power) X(package_epp_mask) \
    X(cpuid_model) X(core_topology) X(hwp_enabled) X(epp_before) X(epp_after) X(pkg_temp_c) \
    X(acpi_temp_ok) X(acpi_fan_ok) X(acpi_kbd_bl_ok) X(kbd_bl_level) X(acpi_error) X(last_failure)
#define DECLARE(name) unsigned name=0;
    FLMH_FIELDS(DECLARE)
#undef DECLARE
    bool same(const PlatformDiag &other) const {
#define COMPARE(name) if (name!=other.name) return false;
        FLMH_FIELDS(COMPARE)
#undef COMPARE
        return true;
    }
    template<class Service> bool publish(Service &service) const {
        OSDictionary *dict=OSDictionary::withCapacity(17);
        if (!dict) return false;
        bool ok=true;
#define ADD(name) { OSNumber *n=OSNumber::withNumber(name,32); \
        ok=ok && n && dict->setObject(#name,n); if (n) n->release(); }
        FLMH_FIELDS(ADD)
#undef ADD
#undef FLMH_FIELDS
        ok=ok && service.setProperty("FLMHPlatformDiag",dict);
        dict->release();
        return ok;
    }
};
