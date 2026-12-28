// SPDX-License-Identifier: MIT
#pragma once
#include "DisplayPipeSync.hpp"
#include "DptPool.hpp"
#include "EdidAndPower.hpp"
#include "../hw/Panel.hpp"

namespace xe {
class Transaction {
    DptPool *pool=nullptr;
    Panel panel;
    DisplayPipe pipe;
    DisplayPipeSync sync;
    uint64_t active = 0, sequence = 0, stamp = 0, submittedAt = 0;
    PanelMode mode{};
    uint32_t address = 0, displayed = 0;
    bool programmed = false, tiledDpt = false;
    void *context;
    void (*signalTransactionComplete)(void *, uint64_t);
public:
    DisplayPower power;
    unsigned drains=0, cancelled=0, firstFrames=0;
    bool awaitingFrame=false;
    // StopFlips runs with admission closed. Never unpin an armed surface
    // until the owner has positively identified the replacement scanout.
    template<class Restore> bool drain(Restore restore) {
        if (!restore(displayed,programmed ? address:0)) return false;
        if (pool && !pool->cancel(active)) return false;
        pool=nullptr;
        panel.disarm();
        displayed=address=0;
        programmed=false;
        pipe={};
        sync.cancel();
        awaitingFrame=false;
        ++drains;
        if (active) {
            active=0;
            ++cancelled;
            signalTransactionComplete(context,0);
        }
        return true;
    }
    Transaction(XeMMIO io, void *ctx, void (*done)(void *, uint64_t), unsigned linkBpc=10)
        : panel(io), context(ctx), signalTransactionComplete(done) {
        mode.bpc=linkBpc;
        mode.rgb10a2=linkBpc==10;
    }
    bool requestIdle(const IdleWindow &w) { return !active && sequence && panel.idle(w); }
    const Panel &status() const { return panel; }
    bool activity() { return panel.activity(); }
    bool submitTransaction(uint64_t fence, uint32_t pinnedGGTT, uint64_t guard, bool dpt = false);
    bool importSurface(DptPool &dpt,DptPool::Key key,const XeSurfaceLayout &layout,
                       DptPool::Pages pages,uint64_t fence,uint64_t guard) {
        if (!idle() || !dpt.insert(key,layout,pages)) return false;
        bool ok=submitSurface(dpt,key,fence,guard);
        dpt.release(key); // only the pending/live plane may retain the pin
        return ok;
    }
    bool submitSurface(DptPool &dpt,DptPool::Key key,uint64_t fence,uint64_t guard);
    bool produced(uint64_t fence, uint64_t ns);
    Panel::Result vblank(uint64_t seq, uint64_t ns, bool expired = false);
    const DisplayPipeSync::Stats &stats() const { return sync.stats(); }
    void setRefresh(unsigned hz) {
        if (active || (hz!=60 && hz!=120)) return;
        mode.hz=hz;
        sync.setPeriod(PanelMode::frameNs*(120/hz));
    }
    uint32_t scanout() const { return displayed; }
    void releaseScanout() { displayed=0; }
    bool idle() const { return !active; }
};
}
