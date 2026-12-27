// SPDX-License-Identifier: MIT
#pragma once
#include "CounterBank.hpp"
#include "../../XeMTLDriver/Segment.h"

namespace xe {
struct Admission : CounterBank<5> {
    enum Reason { oversized, bounds, malformed, excess, preemptions };
    bool reject(Reason reason) { add(reason); return false; }
    bool command(const void *data, uintptr_t bytes) {
        if (!data || bytes<sizeof(XeKernelCommand)) return reject(bounds);
        if (bytes>sizeof(XeKernelCommand)) return reject(oversized);
        XeKernelCommand c;
        __builtin_memcpy(&c,data,sizeof(c));
        if (c.bytes>bytes) return reject(bounds);
        if (c.opcode!=2 || c.bytes!=sizeof(c) || c.timestamp) return reject(malformed);
        return true;
    }
};
extern Admission admission;

// Called under the device workloop gate. Owner, priority and quantum count
// come from the trusted scheduler, never from the command payload. Reconsider
// priority after each bounded quantum, preserving FIFO within each class.
class Scheduler {
public:
    enum Priority : unsigned { High, Normal, Background };
    struct Job { uint64_t token; unsigned remaining; };
    static constexpr unsigned limit=16;
private:
    struct Lane { Job jobs[limit]; unsigned head, count; } lanes[3]{};
    unsigned running=3;
    Admission &stats;
public:
    explicit Scheduler(Admission &s):stats(s) {}
    bool submitJob(Priority, Job, const void *data, uintptr_t bytes);
    bool next(Job &out);
};
}
