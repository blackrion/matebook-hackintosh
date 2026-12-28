// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#ifdef KERNEL
#include <IOKit/IOMessage.h>
#endif

namespace flmh {
#ifdef KERNEL
// Private, synchronous IOService message. Argument is monotonic us by value.
constexpr unsigned typingMessage=iokit_vendor_specific_msg(0x4b44);
#else
constexpr unsigned typingMessage=0x4b44;
#endif
class Typing {
    alignas(8) uint64_t stamp=0;
public:
    void clear() { __atomic_store_n(&stamp,0,__ATOMIC_RELAXED); }
    void press(uint64_t us) {
        auto old=__atomic_load_n(&stamp,__ATOMIC_RELAXED);
        while (old<us && !__atomic_compare_exchange_n(&stamp,&old,us,false,
                                                     __ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
    }
    bool recent(uint64_t now,uint64_t window) const {
        auto t=__atomic_load_n(&stamp,__ATOMIC_RELAXED);
        return t && now>=t && now-t<window;
    }
};
}
