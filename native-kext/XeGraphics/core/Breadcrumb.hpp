// SPDX-License-Identifier: MIT
#pragma once
namespace xe {
// Per call site, per load. Subsequent IRQs only read a byte.
struct FirstTouch {
    bool seen=false;
    bool take() {
        return !__atomic_load_n(&seen,__ATOMIC_RELAXED) &&
               !__atomic_exchange_n(&seen,true,__ATOMIC_RELAXED);
    }
};
}
#define XE_FIRST(...) do { \
    static xe::FirstTouch firstTouch; \
    if (XE_ALLOW_LIVE_HW_START && firstTouch.take()) IOLog(__VA_ARGS__); \
} while (0)
#define XE_FIRST_KIND(kind, ...) do { \
    static xe::FirstTouch firstTouch[4]; \
    unsigned _xeKind=unsigned(kind); \
    if (XE_ALLOW_LIVE_HW_START && _xeKind<4 && firstTouch[_xeKind].take()) IOLog(__VA_ARGS__); \
} while (0)
