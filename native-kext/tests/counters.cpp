// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/Counters.hpp"
#include "../XeFramebuffer/core/FbCounters.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>

template<class Bank> static void exercise(Bank &bank, const char *const (&names)[6]) {
    for (unsigned i=0; i<6; ++i) {
        assert(!strcmp(bank.names[i],names[i]));
        assert(!bank.snapshot().value[i]);
        bank.add(i,i+1);
        assert(bank.snapshot().value[i]==i+1);
    }
    constexpr unsigned iterations=20000;
    std::atomic<unsigned> ready{0}, done{0};
    std::atomic<bool> go{false};
    std::thread writers[4];
    for (auto &thread : writers) thread=std::thread([&] {
        ++ready;
        while (!go.load()) std::this_thread::yield();
        for (unsigned n=0; n<iterations; ++n)
            for (unsigned i=0; i<6; ++i) bank.add(i);
        ++done;
    });
    while (ready.load()!=4) std::this_thread::yield();
    go=true;
    do {
        auto s=bank.snapshot();
        // Each writer is at most one increment ahead on any earlier field.
        for (unsigned i=1; i<6; ++i) {
            assert(s.value[i]-i <= s.value[i-1]-(i-1));
            assert(s.value[0]-(s.value[i]-i) <= 4);
        }
    } while (done.load()!=4);
    for (auto &thread : writers) thread.join();
    auto final=bank.snapshot();
    for (unsigned i=0; i<6; ++i) assert(final.value[i]==4*iterations+i+1);
    bank.add(0,UINT64_MAX);
    bank.add(0);
    assert(bank.snapshot().value[0]==UINT64_MAX);
}

int main() {
    exercise(xe::graphicsCounters, {"dispatch_faults","missed_irq","fallback_wakeups",
                                   "tlb_rt_us","rc6_transitions","mc6_transitions"});
    exercise(xe::fbCounters, {"vbl_miss","steady_miss","late_prod","psr2_entries",
                             "fbc_active","bpc10_active"});
    puts("XeCounters: 12/12 exact, four writers, coherent snapshots, saturation passed");
}
