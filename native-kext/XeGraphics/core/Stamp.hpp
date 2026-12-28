// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
// One independent event timeline. Compare modulo 2^32, never wake for a duplicate
// interrupt, a stale write or a scheduling acknowledgement.
class Stamp {
    uint32_t last = 0;
    bool online = false;
public:
    void start(uint32_t initial) { last = initial; __atomic_store_n(&online, true, __ATOMIC_RELEASE); }
    bool ready() const { return __atomic_load_n(&online, __ATOMIC_ACQUIRE); }
    void stop() { __atomic_store_n(&online, false, __ATOMIC_RELEASE); }
    bool advance(uint32_t value) {
        uint32_t distance = value-last;
        if (!ready() || !distance || distance >= 0x80000000u) return false;
        last = value;
        return true;
    }
};
}

namespace xe {
// The hardware completion token occupies cache line 1. Family2 event
// channels must never observe that token as one of their own stamps.
class StampBank {
    Stamp channels[3];
    unsigned count=0;
public:
    static constexpr unsigned limit=3;
    static constexpr unsigned offset(unsigned i) { return i ? (i+1)*64 : 0; }
    bool start(unsigned *base,unsigned n) {
        if (!base || !n || n>limit || count) return false;
        for (unsigned i=0;i<n;i++)
            channels[i].start(__atomic_load_n(base+offset(i)/4,__ATOMIC_ACQUIRE));
        __atomic_store_n(&count,n,__ATOMIC_RELEASE);
        return true;
    }
    unsigned size() const { return __atomic_load_n(&count,__ATOMIC_ACQUIRE); }
    bool ready() const { return size()!=0; }
    void stop() {
        __atomic_store_n(&count,0,__ATOMIC_RELEASE);
        for (auto &s:channels) s.stop();
    }
    bool advance(unsigned i,uint32_t value) { return i<size() && channels[i].advance(value); }
};
}
