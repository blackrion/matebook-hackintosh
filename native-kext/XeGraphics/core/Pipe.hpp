// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
// The display owner retains the event and transaction until done/cancel.
// Completion is authorized only by a matching hardware latch.
struct Flip {
    void *event;
    uint64_t fence, guard;
    uint32_t ggtt;
    bool dpt = false;
    // V4: no invented producer token. A nonzero address selects a pinned
    // linear scanout, zero leaves the current plane untouched.
    bool display = false;
};
static_assert(sizeof(Flip)==32);
struct Pipe {
    void *resource = nullptr, *transaction = nullptr;
    void *completed = nullptr;
    Flip pending{};
    bool latched = false;
    bool bind(void *r) {
        if (!r || resource) return false;
        resource = r;
        return true;
    }
    bool submit(void *t, Flip flip) {
        if (!flip.ggtt || (flip.ggtt&4095)) return false;
        return begin(t,flip);
    }
    // A dynamic slot is allocated under the framebuffer lock after begin.
    bool begin(void *t, Flip flip) {
        if (!resource || transaction || !t || !flip.event) return false;
        if (flip.display ? (flip.fence || flip.guard || flip.dpt || (flip.ggtt&4095)) : !flip.fence)
            return false;
        completed = nullptr;
        transaction = t;
        pending = flip;
        return true;
    }
    bool finish(uint64_t fence,bool display) {
        if (!fence && !display) return retireCancelled();
        return pending.display==display && latch(fence) && signal(pending.event);
    }
    bool latch(uint64_t fence) {
        if (!transaction || latched || pending.fence != fence) return false;
        latched = true; return true;
    }
    bool signal(void *event) {
        if (!latched || pending.event != event) return false;
        completed = transaction;
        cancel();
        return true;
    }
    // Terminal cancellation after confirmed handback. Wake Family2 waiters
    // without setting latched or signalling a successful producer fence.
    bool retireCancelled() {
        if (!transaction) return false;
        completed=transaction;
        cancel();
        return true;
    }
    void cancel() { pending = {}; transaction = nullptr; latched = false; }
};
}
