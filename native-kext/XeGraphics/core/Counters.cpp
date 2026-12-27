// SPDX-License-Identifier: MIT
#include "Counters.hpp"
namespace xe {
Counters graphicsCounters;
const char *Counters::names[9] = {
    "dispatch_faults", "missed_irq", "fallback_wakeups", "tlb_rt_us", "rc6_transitions", "mc6_transitions", "hang", "reset", "banned_clients"
};
}
