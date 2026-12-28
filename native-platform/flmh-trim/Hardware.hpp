// SPDX-License-Identifier: MIT
#pragma once
#include "Policy.hpp"

namespace flmh {
using Word = unsigned long long;
constexpr unsigned enable = 0x770, capabilities = 0x771, request = 0x774, thermal = 0x1b1, tempTarget = 0x1a2;
constexpr Word mask = 0xffULL << 24;
struct Leaf { unsigned a, b, c, d; };

template<class Backend>
class Hardware {
    struct Cpu {
        unsigned apic = 0, kind = 0;
        Word original = 0;
        bool saved = false, ok = false, enabled = false;
        unsigned observed=Policy::invalid;
    } cpu[16]{};
    enum class Pass { Identify, Probe, Apply, Restore } pass{};
    unsigned target = Policy::invalid;
    unsigned overflow = 0;
    Backend &io;

    bool identify(Cpu &c) {
        auto id = io.cpuid(0);
        if (id.a < 0x1f || id.b != 0x756e6547 || id.d != 0x49656e69 || id.c != 0x6c65746e)
            return false;
        auto signature = io.cpuid(1);
        if (!io.index()) model=((signature.a>>12)&0xf0)|((signature.a>>4)&15);
        constexpr unsigned features = (1u<<6)|(1u<<7)|(1u<<10); // package thermal, HWP, EPP
        if ((signature.a & 0x0fff0ff0) != 0xa06a0 || !(signature.d & 32) ||
            (signature.c >> 31) || !(io.cpuid(7).d & (1u<<15)) ||
            (io.cpuid(6).a & features) != features || io.cpuid(0x80000000).a < 0x80000004)
            return false;
        char brand[48];
        for (unsigned i=0; i<3; ++i) {
            auto part = io.cpuid(0x80000002+i);
            __builtin_memcpy(brand+16*i,&part,16);
        }
        constexpr char expectedBrand[] = "Intel(R) Core(TM) Ultra 5 125H";
        if (__builtin_memcmp(brand,expectedBrand,sizeof(expectedBrand))) return false;
        auto level = io.cpuid(0x1f);
        unsigned kind = io.cpuid(0x1a).a >> 24;
        if (((level.c>>8)&255)!=1 || (level.a&31)!=1 ||
            (kind!=0x40 && kind!=0x20) || (level.b&65535)!=(kind==0x40 ? 2u : 1u) ||
            (c.saved && (c.apic!=level.d || c.kind!=kind))) return false;
        c.apic=level.d;
        c.kind=kind;
        return true;
    }

    bool visit(Cpu &c, unsigned index) {
        if (pass==Pass::Restore && !c.saved) return true;
        if (pass==Pass::Identify) return identify(c);
        if (io.cpuid(0x1f).d!=c.apic) return false;
        Word pm, value;
        if (!io.read(enable,pm) || pm!=1) return false;
        c.enabled=true;
        if (pass==Pass::Probe) {
            Word caps;
            if (!io.read(capabilities,caps) || caps==~0ULL || (caps&0xffffffff)==0xffffffff || !(caps&255) || (caps&255)<((caps>>24)&255))
                return false;
            if (!index) {
                Word status, tj;
                if (io.read(thermal,status) && status && status!=~0ULL && !(status>>32)) {
                    delta=(status>>16)&127;
                    if (io.read(tempTarget,tj) && !(tj>>32)) {
                        unsigned limit=(tj>>16)&255;
                        if (limit>=60 && limit<=125 && delta<=limit) temp=limit-delta;
                    }
                }
            }
        }
        if (!io.read(request,value) || !value || value==~0ULL) return false;
        c.observed=(value>>24)&255;
        // Package-owned EPP cannot be overridden without changing a validity bit.
        if (pass!=Pass::Restore && (value&(1ULL<<42)) && !(value&(1ULL<<60))) return false;
        if (pass==Pass::Probe) return true;
        if (!c.saved) {
            c.original=value;
            c.saved=true;
        }
        Word epp = pass==Pass::Restore ? c.original&mask : Word(target)<<24;
        Word next = (value&~mask) | epp;
        if (next!=value && (!io.writeRequest(next) || !io.read(request,value) || value!=next))
            return false;
        c.observed=(value>>24)&255;
        if (pass==Pass::Restore) c.saved=false;
        return true;
    }
    static void action(void *arg) {
        auto &self=*static_cast<Hardware *>(arg);
        unsigned i=self.io.index();
        if (i>=16) {
            __atomic_store_n(&self.overflow,1u,__ATOMIC_RELAXED);
            return;
        }
        auto &c=self.cpu[i];
        c.ok=self.visit(c,i);
    }
    // Synchronous rendezvous. Each logical CPU owns exactly one slot.
    bool run(Pass step) {
        pass=step;
        overflow=0;
        for (auto &c:cpu) c.ok=false;
        io.each(action,this);
        for (auto &c:cpu) if (!c.ok) return false;
        return !overflow;
    }
    bool topology() {
        unsigned p=0, e=0;
        for (auto &c:cpu) {
            unsigned siblings=0;
            for (auto &other:cpu) {
                if (&c==&other || (c.apic>>1)!=(other.apic>>1)) continue;
                if (c.apic==other.apic || c.kind!=other.kind) return false;
                ++siblings;
            }
            if (c.kind==0x40 && siblings==1) ++p;
            else if (c.kind==0x20 && !siblings) ++e;
            else return false;
        }
        measured={p/2,e,p+e};
        return measured.valid();
    }
public:
    Topology measured{};
    unsigned model=0, temp=Policy::invalid, before=Policy::invalid, after=Policy::invalid;
    bool enabled=false;
    enum Fault : unsigned { None, Identity, Probe, ReadOnly, Write, Restore };
    Fault fault=None;
    unsigned delta=Policy::invalid; // digital readout below package TCC activation, not absolute Celsius
    explicit Hardware(Backend &backend):io(backend) {}
    bool pending() const {
        for (auto &c:cpu) if (c.saved) return true;
        return false;
    }
    bool restore() {
        if (pending()) {
            for (auto &c:cpu) c.observed=Policy::invalid;
            run(Pass::Restore);
            after=cpu[0].observed;
        }
        target=Policy::invalid;
        if (pending()) fault=Restore;
        return !pending();
    }
    bool apply(Profile profile) {
        if (target==Policy::invalid && !restore()) return false;
        measured={};
        model=0;
        before=after=temp=delta=Policy::invalid;
        enabled=false;
        fault=Identity;
        for (auto &c:cpu) {
            c.enabled=false;
            c.observed=Policy::invalid;
        }
        if (Policy::target(profile)!=Policy::invalid && run(Pass::Identify) && topology()) {
            fault=Probe;
            bool ready=run(Pass::Probe);
            enabled=true;
            for (auto &c:cpu) enabled &= c.enabled;
            before=after=cpu[0].observed;
            if (ready) {
                target=Policy::target(profile);
                if (!io.writable) {
                    fault=ReadOnly;
                    for (auto &c:cpu) if (c.observed!=target) return false;
                    fault=None;
                    return true;
                }
                fault=Write;
                if (run(Pass::Apply)) {
                    after=cpu[0].observed;
                    fault=None;
                    return true;
                }
            }
        }
        restore();
        return false;
    }
};
}
