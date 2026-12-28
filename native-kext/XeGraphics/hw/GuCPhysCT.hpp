// SPDX-License-Identifier: MIT
#pragma once
#include "../core/GuCTransport.hpp"
#include "Hardware.hpp"

namespace xe {
// GT0, coherent WB GGTT mapping. Single producer/consumer per direction.
// Linux guc_communication_ctb_abi.h and the 7D55 70.53.0 CT allocation.
struct guc_ct_buffer_desc {
    uint32_t head, tail, status, reserved[13];
};
static_assert(sizeof(guc_ct_buffer_desc) == 64);
struct CTMemory {
    guc_ct_buffer_desc tx;
    uint8_t pad[2048-64];
    guc_ct_buffer_desc rx;
    uint8_t pad2[2048-64];
    uint32_t h2g[1024], g2h[32768];
};
static_assert(sizeof(CTMemory) == 0x22000 && __builtin_offsetof(CTMemory, rx) == 2048 &&
              __builtin_offsetof(CTMemory, h2g) == 4096 && __builtin_offsetof(CTMemory, g2h) == 8192);

class Contexts;
class GuCPhysCT {
    friend class Contexts;
    const Contexts *clients=nullptr;
    XeMMIO io{};
    CTMemory *mem = nullptr;
    uint32_t notify=0x1901f0, flag=0x190240;
    uint16_t sequence=0;
    uint32_t sent = 0, consumed = 0;
    bool request(uint32_t action, uint32_t arg, uint32_t value);
public:
    bool enable(XeMMIO, CTMemory *, uint32_t ggtt, bool media=false);
    bool softReset() { return mem && request(0x5507,0,0); }
    bool command(const uint32_t *,unsigned);
    bool drained() const;
    bool drainLate();
    // Invalidate CPU access only. The owner must stop DMA before reuse.
    void invalidate() { mem = nullptr; clients=nullptr; }
    CTB::Result put(const uint32_t *, unsigned, uint16_t);
    CTB::Result get(uint32_t *, unsigned, unsigned &, uint16_t &, bool lateOnly=false);
};
}
