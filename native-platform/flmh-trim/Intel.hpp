// SPDX-License-Identifier: MIT
#pragma once
#include "Hardware.hpp"
extern "C" int cpu_number(void);
extern "C" void mp_rendezvous_no_intrs(void (*)(void *), void *);
extern "C" int rdmsr_carefully(unsigned, unsigned *, unsigned *);

struct Intel {
    unsigned index() const { return static_cast<unsigned>(cpu_number()); }
    void each(void (*fn)(void *), void *arg) { mp_rendezvous_no_intrs(fn,arg); }
    flmh::Leaf cpuid(unsigned leaf) const {
        flmh::Leaf v;
        asm volatile("cpuid" : "=a"(v.a),"=b"(v.b),"=c"(v.c),"=d"(v.d) : "a"(leaf),"c"(0));
        return v;
    }
    bool read(unsigned reg, flmh::Word &value) const {
        unsigned lo, hi;
        if (rdmsr_carefully(reg,&lo,&hi)) return false;
        value=(flmh::Word(hi)<<32)|lo;
        return true;
    }
    // No general-purpose write API. Only reached after this CPU's guarded reads.
    bool writeRequest(flmh::Word value) const {
        asm volatile("wrmsr" :: "c"(flmh::request),"a"(unsigned(value)),
                     "d"(unsigned(value>>32)) : "memory");
        return true;
    }
};
