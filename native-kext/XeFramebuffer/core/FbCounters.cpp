// SPDX-License-Identifier: MIT
#include "FbCounters.hpp"
namespace xe {
FbCounters fbCounters;
const char *FbCounters::names[6] = {
    "vbl_miss", "steady_miss", "late_prod", "psr2_entries", "fbc_active", "bpc10_active"
};
}
