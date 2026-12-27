// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/core/CounterBank.hpp"

namespace xe {
struct FbCounters : CounterBank<6> {
    enum Field { vbl_miss, steady_miss, late_prod, psr2_entries, fbc_active, bpc10_active };
    static const char *names[6];
};
extern FbCounters fbCounters;
}
