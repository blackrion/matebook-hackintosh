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
};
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
        if (!resource || transaction || !t || !flip.event || !flip.fence) return false;
        completed = nullptr;
        transaction = t;
        pending = flip;
        return true;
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
