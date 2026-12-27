// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
// Single RCS channel. Compare modulo 2^32, never wake for a duplicate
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
