// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/core/CounterBank.hpp"

namespace xe {
struct FbCounters : CounterBank<9> {
    enum Field { vbl_miss, steady_miss, late_prod, psr2_entries, fbc_active, bpc10_active, late_flip, intervals, jitter_ns };
    static const char *names[9];
};
extern FbCounters fbCounters;
}
