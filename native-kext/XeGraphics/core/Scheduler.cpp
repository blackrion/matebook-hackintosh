// SPDX-License-Identifier: MIT
#include "Scheduler.hpp"

namespace xe {
Admission admission;
bool Scheduler::submitJob(Priority priority, Job job, const void *data, uintptr_t bytes) {
    if (priority>Background || !job.token || !job.remaining || job.remaining>4096)
        return stats.reject(Admission::bounds);
    if (!stats.command(data,bytes)) return false;
    auto &lane=lanes[priority];
    if (lane.count==limit) return stats.reject(Admission::excess);
    lane.jobs[(lane.head+lane.count++)%limit]=job;
    return true;
}

bool Scheduler::next(Job &out) {
    for (unsigned p=0;p<3;p++) {
        auto &lane=lanes[p];
        if (!lane.count) continue;
        if (running<3 && p<running) stats.add(Admission::preemptions);
        auto &job=lane.jobs[lane.head];
        --job.remaining;
        out=job;
        running=p;
        if (!job.remaining) {
            lane.head=(lane.head+1)%limit;
            --lane.count;
            running=3;
        }
        return true;
    }
    return false;
}
}
