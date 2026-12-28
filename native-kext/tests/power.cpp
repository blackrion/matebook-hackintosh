// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/Counters.hpp"
#include <initializer_list>
#include "../XeGraphics/hw/PowerMgmt.hpp"
#include <cassert>
#include <cstdio>
using namespace xe;
#include "PowerSim.hpp"
#include "Sleep.inc"
int main() {
    sleepTest();
    for (unsigned gt: {0u,1u}) {
        for (unsigned fail=0,limit=1;fail<=limit;fail++) {
            PowerSim s{gt,fail};
            PowerMgmt m;
            auto field=gt ? Counters::mc6_transitions : Counters::rc6_transitions;
            auto prior=graphicsCounters.snapshot().value[field];
            auto start=[&]{return m.start(s.bus(),gt,s.page,0x2000,400,1800,1400);};
            assert(!m.start(s.bus(),gt,s.page,1,400,1800,1400) && !m.submit(true));
            bool ok=start() && s.mhz==(gt?0u:400u) && s.gated && s.rc && !s.held && m.pollIdle() &&
                (++s.counter,m.pollIdle()) && m.state()==PowerMgmt::Resident &&
                m.submit(false) && m.submit(true) && m.submit(true) && s.held && s.mhz==1400 &&
                !m.suspend() && m.retire(true) && s.mhz==1400 && m.retire(true) &&
                !m.retire(true) && s.mhz==400 && m.retire(false) && m.suspend() && s.reset &&
                !m.submit(false) && start() && m.submit(true) && m.retire(true);
            if (!fail) {
                assert(ok && graphicsCounters.snapshot().value[field]==prior+1);
                limit=s.step;
            }
            else assert(!ok && m.state()==PowerMgmt::Fault);
            assert(!s.held);
        }
        for (int over=0;over<2;over++) {
            PowerSim s{gt,0};
            PowerMgmt m;
            assert(!m.start(s.bus(),gt,s.page,8192,over?400:399,over?1801:1800,1400));
            assert(m.state()==PowerMgmt::Fault && !s.held && !s.ceiling);
        }
        for (int ready=0;ready<2;ready++) {
            PowerSim s{gt,0}; s.ready=ready;
            PowerMgmt m;
            assert(m.start(s.bus(),gt,s.page,8192,400,1800,1400)==ready);
            if (ready) for (int i=0;i<1000;i++) assert(m.pollIdle()==(i<999));
            else assert(s.ticks==1000);
            assert(m.state()==PowerMgmt::Fault && !s.held);
        }
    }
    puts("GT0 RC6 + GT1 MC6 SLPC boost, suspend/resume, transport failures and timeouts passed");
}
