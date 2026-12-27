// SPDX-License-Identifier: MIT
#include "FbCounters.hpp"
namespace xe {
FbCounters fbCounters;
const char *FbCounters::names[9] = {
    "vbl_miss", "steady_miss", "late_prod", "psr2_entries", "fbc_active", "bpc10_active", "late_flip", "intervals", "jitter_ns"
};
}
