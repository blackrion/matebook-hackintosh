// SPDX-License-Identifier: MIT
#pragma once
#include "DisplayPipeSync.hpp"
#include "EdidAndPower.hpp"
#include "../hw/Panel.hpp"

namespace xe {
class Transaction {
    Panel panel;
    DisplayPipe pipe;
    DisplayPipeSync sync;
    uint64_t active = 0, sequence = 0, stamp = 0;
    uint32_t address = 0;
    bool programmed = false, tiledDpt = false;
    void *context;
    void (*signalTransactionComplete)(void *, uint64_t);
public:
    DisplayPower power;
    Transaction(XeMMIO io, void *ctx, void (*done)(void *, uint64_t))
        : panel(io), context(ctx), signalTransactionComplete(done) {}
    bool requestIdle(const IdleWindow &w) { return !active && sequence && panel.idle(w); }
    bool activity() { return panel.activity(); }
    bool submitTransaction(uint64_t fence, uint32_t pinnedGGTT, uint64_t guard, bool dpt = false);
    bool produced(uint64_t fence, uint64_t ns);
    Panel::Result vblank(uint64_t seq, uint64_t ns, bool expired = false);
    const DisplayPipeSync::Stats &stats() const { return sync.stats(); }
    bool idle() const { return !active; }
};
}
