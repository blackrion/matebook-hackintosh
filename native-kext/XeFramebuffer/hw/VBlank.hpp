// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Transaction.hpp"
namespace xe {
class VBlank {
    uint64_t sequence = 0;
    uint32_t last = 0;
public:
    Panel::Result handle(XeMMIO, Transaction &, uint32_t master, uint64_t ns, bool expired = false);
};
}
