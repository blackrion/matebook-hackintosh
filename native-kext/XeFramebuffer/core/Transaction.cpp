// SPDX-License-Identifier: MIT
#include "Transaction.hpp"

namespace xe {
bool Transaction::submitDisplay(uint32_t linear) {
    if (!signalTransactionComplete || !idle() || !activity() || sequence==UINT64_MAX) return false;
    bool armed=false;
    if (linear && (mode.bpc!=8 || !panel.linear(linear,mode.hz,armed))) return false;
    submittedFrame=panel.frameCount();
    submittedAt=sequence;
    address=linear;
    programmed=armed;
    displayPending=true;
    ++displayQueued;
    return true;
}

bool Transaction::submitTransaction(uint64_t fence, uint32_t pinnedGGTT, uint64_t guard, bool dpt) {
    if (!activity() || !signalTransactionComplete || !idle() || !sequence || sequence == UINT64_MAX || !pinnedGGTT ||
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
    if (displayPending) {
        sync.vblank(seq,ns,true); // keep the next fenced target on the same timeline
        // An MSI captured before admission can still be in flight.
        auto delta=panel.frameCount()-submittedFrame;
        if (!delta || delta>=0x80000000u) return R::Pending;
        if (programmed) {
            auto status=panel.vblank(expired || age>=2);
            if (status==R::Restored) {
                displayPending=programmed=false;
                ++cancelled;
                return status;
            }
            if (status!=R::Latched) return status;
        }
        if (address) { displayed=address; linearLive=true; ++linearRetired; }
        displayPending=programmed=false;
        ++displayRetired;
        return R::Idle;
    }
    bool overdue=awaitingFrame && active && age>=2;
    auto result = panel.vblank(expired || overdue);
    if (overdue && !programmed && displayed!=address && result==R::Idle) result=R::Restored;
    if (result == R::Latched) { linearLive=false; displayed=address; programmed=false; }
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
