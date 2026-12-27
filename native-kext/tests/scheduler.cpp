// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/Scheduler.hpp"
#include <cassert>
#include <cstdio>
#include <mutex>
#include <thread>
#include <condition_variable>
using namespace xe;

int main() {
    Admission stats;
    Scheduler queue(stats);
    XeKernelCommand cmd{2,sizeof(cmd),0};
    Scheduler::Job job{};
    for (unsigned i=1;i<=Scheduler::limit;i++)
        assert(queue.submitJob(Scheduler::Background,{i,4096},&cmd,sizeof(cmd)));
    assert(!queue.submitJob(Scheduler::Background,{17,1},&cmd,sizeof(cmd)));
    assert(queue.next(job) && job.token==1);
    assert(queue.submitJob(Scheduler::Normal,{18,2},&cmd,sizeof(cmd)));
    assert(queue.next(job) && job.token==18 && job.remaining==1);
    // An injected virtual clock makes the deadline check independent of
    // sanitizer scheduling. Release at 120 Hz, run 1 ms quanta to completion.
    constexpr uint64_t second=1000000000, slice=1000000;
    uint64_t now=0, background=1, worst=0;
    std::mutex gate;
    std::condition_variable changed;
    unsigned released=0, completed=0;
    constexpr unsigned frames=1200;
    std::thread foreground([&] {
        for (unsigned i=1;i<=frames;i++) {
            std::unique_lock lock(gate);
            changed.wait(lock,[&]{return completed==i-1;});
            assert(queue.submitJob(Scheduler::High,{1000+i,1},&cmd,sizeof(cmd)));
            released=i;
            changed.notify_all();
        }
    });
    std::thread inject([&] {
        for (unsigned i=1;i<=1000;i++) {
            XeKernelCommand bad=cmd;
            bad.timestamp=i;
            std::lock_guard lock(gate);
            assert(!queue.submitJob(Scheduler::High,{1,1},&bad,sizeof(bad)));
            assert(!queue.submitJob(Scheduler::Normal,{1,1},&cmd,sizeof(cmd)-1));
            assert(!queue.submitJob(Scheduler::Background,{1,1},&cmd,UINTPTR_MAX));
            bad.bytes=UINT32_MAX;
            assert(!queue.submitJob(Scheduler::High,{1,1},&bad,sizeof(bad)));
        }
    });
    for (unsigned i=1;i<=frames;i++) {
        std::unique_lock lock(gate);
        changed.wait(lock,[&]{return released==i;});
        uint64_t release=(i-1)*second/120, deadline=i*second/120;
        assert(queue.next(job) && job.token==1000+i && !job.remaining);
        now+=slice;
        assert(now<=deadline);
        if (now-release>worst) worst=now-release;
        if (i==1) {
            assert(queue.next(job) && job.token==18 && !job.remaining);
            now+=slice;
        }
        while (now<deadline) {
            assert(queue.next(job) && job.token==background/4096+1);
            ++background;
            now+=slice;
        }
        completed=i;
        changed.notify_all();
    }
    foreground.join();
    inject.join();
    unsigned remaining=0;
    while (queue.next(job)) ++remaining;
    assert(remaining+background==Scheduler::limit*4096 && worst<=2*slice);
    auto counters=stats.snapshot();
    assert(counters.value[Admission::malformed]==1000 && counters.value[Admission::bounds]==2000 &&
           counters.value[Admission::oversized]==1000 && counters.value[Admission::excess]==1 &&
           counters.value[Admission::preemptions]>=frames);
    printf("QoS simulated 120Hz 1200/1200 first slice, %llu preemptions, worst=%llu ns, 4000/4000 rejected, quota=1\n",
           counters.value[Admission::preemptions],worst);
}
