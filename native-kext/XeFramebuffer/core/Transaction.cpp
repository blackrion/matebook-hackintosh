// SPDX-License-Identifier: MIT
#include "Transaction.hpp"

namespace xe {
bool Transaction::submitTransaction(uint64_t fence, uint32_t pinnedGGTT, uint64_t guard, bool dpt) {
    if (!activity() || !signalTransactionComplete || active || !sequence || sequence == UINT64_MAX || !pinnedGGTT ||
        (pinnedGGTT & 4095) || uint64_t(pinnedGGTT)+mode.pitch*mode.h > (1ull<<32) ||
        !sync.arm(fence, guard) || !pipe.enqueueFlip(mode, fence, sequence+1)) return false;
    submittedAt = sequence;
    active = fence;
    tiledDpt = dpt;
    address = pinnedGGTT;
    return true;
}

bool Transaction::submitSurface(DptPool &dpt,DptPool::Key key,uint64_t fence,uint64_t guard) {
    if (!mode.rgb10a2) return false; // Imported scanout slots are RGB10A2 only.
    auto target=dpt.queue(key,fence);
    if (!target) return false;
    if (!submitTransaction(fence,target,guard,true)) {
        dpt.cancel(fence);
        return false;
    }
    pool=&dpt;
    return true;
}

bool Transaction::produced(uint64_t fence, uint64_t ns) {
    if (!active || active != fence || programmed || ns < stamp) return false;
    auto next = sync;
    if (!next.signal(fence, ns) ||
        !panel.arm(address, mode.pitch, tiledDpt, (PanelMode::clockHz+500)/1000, mode.hz, mode.bpc)) return false;
    sync = next;
    programmed = pipe.produced(fence);
    return programmed;
}

Panel::Result Transaction::vblank(uint64_t seq, uint64_t ns, bool expired) {
    using R = Panel::Result;
    if (seq <= sequence || ns <= stamp) return R::Fault;
    sequence = seq;
    stamp = ns;
    // A lost producer after resume cannot keep the Family2 event forever.
    // Two real VBlanks bound the wait. An armed plane still requires hardware
    // restoration before cancellation, even on timeout.
    auto age=seq-submittedAt;
    bool overdue=awaitingFrame && active && age>=2;
    auto result = panel.vblank(expired || overdue);
    if (overdue && !programmed && displayed!=address && result==R::Idle) result=R::Restored;
    if (result == R::Latched) { displayed=address; programmed=false; }
    if (result == R::Restored) {
        // The old plane is live again. Never signal the failed frame.
        awaitingFrame=false;
        ++cancelled;
        if (pool && !pool->cancel(active)) return R::Fault;
        pool=nullptr;
        sync.cancel();
        pipe = {};
        active = 0;
        programmed = false;
    }
    uint64_t done = sync.vblank(seq, ns, !programmed);
    if (result == R::Restoring || result == R::Restored || result == R::Fault) return result;
    if (!done) return active ? R::Pending : R::Idle;
    if (pipe.vblank(seq) != done || done != active) return R::Fault;
    active = 0;
    if (pool && !pool->retire(done,displayed)) return R::Fault;
    pool=nullptr;
    if (awaitingFrame && age==1) ++firstFrames;
    awaitingFrame=false;
    signalTransactionComplete(context, done);
    return R::Latched;
}
}
