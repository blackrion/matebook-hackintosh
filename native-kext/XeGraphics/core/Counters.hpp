// SPDX-License-Identifier: MIT
#pragma once
#include "CounterBank.hpp"

namespace xe {
struct Counters : CounterBank<6> {
    enum Field { dispatch_faults, missed_irq, fallback_wakeups, tlb_rt_us, rc6_transitions, mc6_transitions };
    static const char *names[6];
};
extern Counters graphicsCounters;
}
