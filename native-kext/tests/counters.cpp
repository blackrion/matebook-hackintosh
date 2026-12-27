// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/Counters.hpp"
#include "../XeFramebuffer/core/FbCounters.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>

template<class Bank, size_t N> static void exercise(Bank &bank, const char *const (&names)[N]) {
    for (unsigned i=0; i<N; ++i) {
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
            for (unsigned i=0; i<N; ++i) bank.add(i);
        ++done;
    });
    while (ready.load()!=4) std::this_thread::yield();
    go=true;
    do {
        auto s=bank.snapshot();
        // Each writer is at most one increment ahead on any earlier field.
        for (unsigned i=1; i<N; ++i) {
            assert(s.value[i]-i <= s.value[i-1]-(i-1));
            assert(s.value[0]-(s.value[i]-i) <= 4);
        }
    } while (done.load()!=4);
    for (auto &thread : writers) thread.join();
    auto final=bank.snapshot();
    for (unsigned i=0; i<N; ++i) assert(final.value[i]==4*iterations+i+1);
    bank.add(0,UINT64_MAX);
    bank.add(0);
    assert(bank.snapshot().value[0]==UINT64_MAX);
}

#include "../XeGraphics/core/Recovery.hpp"
#include <mutex>
static void recovery() {
    using R=xe::Recovery;
    xe::Counters bank;
    R r(bank);
    std::mutex gate;
    auto ws=r.open();
    auto run=[&](R::Engine e) {
        for (unsigned i=0;i<1000;++i) {
            std::unique_lock<std::mutex> hold(gate);
            auto bad=r.open();
            assert(r.submit(e,bad) && r.submit(e,bad));
            auto keep=r.submit(e,ws);
            auto t=r.head(e);
            assert(r.retire(e,t,true) && !r.retire(e,t,true));
            assert(!r.close(bad) && !r.submit(e,bad));
            auto fresh=r.open();
            assert(r.submit(e,fresh));
            hold.unlock();
            std::this_thread::yield();
            hold.lock();
            assert(!r.acknowledge(e,R::Resetting,true));
            assert(r.acknowledge(e,R::Quiescing,true) && r.close(bad));
            assert(!r.acknowledge(e,R::Resetting,false) && !r.head(e).fence);
            assert(r.acknowledge(e,R::Resetting,true) && r.acknowledge(e,R::Rebinding,true));
            assert(r.head(e).fence==keep && !r.retire(e,{keep,t.epoch}));
            assert(r.retire(e,r.head(e)) && r.retire(e,r.head(e)) && r.close(fresh));
        }
    };
    std::thread a(run,R::RCS0), b(run,R::CCS0);
    a.join(); b.join();
    auto s=bank.snapshot();
    for (unsigned i=xe::Counters::hang;i<=xe::Counters::banned_clients;++i) assert(s.value[i]==2000);
    assert(r.close(ws));
    puts("Recovery: 2000 faults, reset retries, stale completions and replay passed");
}

int main() {
    recovery();
    exercise(xe::graphicsCounters, {"dispatch_faults","missed_irq","fallback_wakeups",
                                   "tlb_rt_us","rc6_transitions","mc6_transitions","hang","reset","banned_clients"});
    exercise(xe::fbCounters, {"vbl_miss","steady_miss","late_prod","psr2_entries",
                             "fbc_active","bpc10_active","late_flip","intervals","jitter_ns"});
    puts("XeCounters: 18/18 exact, four writers, coherent snapshots, saturation passed");
}
