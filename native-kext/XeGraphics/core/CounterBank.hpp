// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#if defined(KERNEL) && XE_ALLOW_LIVE_HW_START
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#endif

namespace xe {
template<unsigned N> class CounterBank {
    static_assert(__atomic_always_lock_free(sizeof(uint64_t), nullptr), "native 64-bit atomics");
    alignas(8) uint64_t values[N]{};
public:
    struct Snapshot { uint64_t value[N]; };
    void add(unsigned index, uint64_t delta = 1) {
        if (index >= N || !delta) return;
        auto &slot = values[index];
        auto old = __atomic_load_n(&slot, __ATOMIC_SEQ_CST);
        // Saturation preserves monotonicity even for a cumulative time counter.
        for (;;) {
            uint64_t next = delta > UINT64_MAX-old ? UINT64_MAX : old+delta;
            if (__atomic_compare_exchange_n(&slot, &old, next, false,
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
        }
    }
    Snapshot snapshot() const {
        // Two equal sequentially consistent collects bracket a common instant.
        // Writers never wait for readers or for an interrupted writer.
        Snapshot s;
        for (;;) {
            for (unsigned i=0; i<N; ++i) s.value[i]=__atomic_load_n(values+i, __ATOMIC_SEQ_CST);
            unsigned i=0;
            while (i<N && s.value[i]==__atomic_load_n(values+i, __ATOMIC_SEQ_CST)) ++i;
            if (i==N) return s;
        }
    }
#if defined(KERNEL) && XE_ALLOW_LIVE_HW_START
    // Only module-lifetime banks and names may be registered. Materialize the
    // dictionary at registry read time, never allocate on an IRQ or flip path.
    bool publish(IORegistryEntry *owner, const char *(&names)[N], const char *property="XeCounters") {
        OSSerializer *serializer = OSSerializer::forTarget(this, [](void *target, void *ref, OSSerialize *out) {
            auto labels = static_cast<const char **>(ref);
            auto s = static_cast<CounterBank *>(target)->snapshot();
            OSDictionary *dict = OSDictionary::withCapacity(N);
            if (!dict) return false;
            bool ok = true;
            for (unsigned i=0; i<N && ok; ++i) {
                OSNumber *n = OSNumber::withNumber(s.value[i], 64);
                ok = n && dict->setObject(labels[i], n);
                if (n) n->release();
            }
            ok = ok && dict->serialize(out);
            dict->release();
            return ok;
        }, names);
        if (!serializer) return false;
        bool ok = owner->setProperty(property, serializer);
        serializer->release();
        return ok;
    }
#endif
};
}
