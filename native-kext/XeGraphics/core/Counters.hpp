// SPDX-License-Identifier: MIT
#pragma once
#include "CounterBank.hpp"

namespace xe {
struct Counters : CounterBank<9> {
    enum Field { dispatch_faults, missed_irq, fallback_wakeups, tlb_rt_us, rc6_transitions, mc6_transitions, hang, reset, banned_clients };
    static const char *names[9];
};
extern Counters graphicsCounters;
}
