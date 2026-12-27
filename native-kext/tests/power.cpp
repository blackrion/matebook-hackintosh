// SPDX-License-Identifier: MIT
#include <initializer_list>
#include "../XeGraphics/hw/PowerMgmt.hpp"
#include <cassert>
#include <cstdio>
using namespace xe;
struct Sim {
    unsigned gt, failAt, step=0, ticks=0, mhz=0, ceiling=0;
    uint32_t page[2048]{}, counter=~0u;
    bool held=false, ready=true, reset=false, ignore=false;
    bool ok() { return ++step != failAt; }
    PowerIO bus() {
        return {this, [](void *p,unsigned gt,bool on) {
            auto &s=*(Sim*)p; assert(gt==s.gt && on!=s.held);
            if (!s.ok()) return false;
            s.held=on; return true;
        }, [](void *p,unsigned gt,const uint32_t *m,unsigned n) {
            auto &s=*(Sim*)p; assert(s.held && gt==s.gt);
            if (!s.ok()) return false;
            if (m[0]==0x3004) { assert(n==2 && m[1]==1); return true; }
            assert(m[0]==0x3003 && n==4);
            if (m[1]==2) {
                assert(m[2]==0x2000 && !m[3] && s.page[0]==8192 && !s.page[1]);
                if (s.ready) s.page[1]=3;
            } else {
                assert(m[1]==0x602 && s.page[1]==3);
                if (m[2]==7) s.ceiling=m[3];
                else if (m[2]==28) { assert(!gt && m[3]<=1); s.ignore=m[3]; }
                else {
                    assert(m[2]==6 && m[3]<=s.ceiling);
                    assert(gt || s.ignore==(m[3]<800));
                    s.mhz=m[3];
                }
            }
            return true;
        }, [](void *p,unsigned gt,uint32_t op) {
            auto &s=*(Sim*)p; assert(s.held && gt==s.gt && op==0x5507);
            return s.reset=s.ok();
        }, [](void *p,uint32_t reg,uint32_t *val) {
            auto &s=*(Sim*)p;
            if (reg==(s.gt?0x138020u:0x138000u)) *val=(24u<<16)|108;
            else if (reg==0x13800c && !s.gt) *val=48;
            else {
                assert(reg==(s.gt?0x138048u:0x138108u));
                *val=s.counter;
            }
            return s.ok();
        }, [](void*,volatile uint32_t*,unsigned){}, [](void *p,unsigned us){
            assert(us==1000); ++((Sim*)p)->ticks;
        }};
    }
};
int main() {
    for (unsigned gt: {0u,1u}) {
        for (unsigned fail=0,limit=1;fail<=limit;fail++) {
            Sim s{gt,fail};
            PowerMgmt m;
            auto start=[&]{return m.start(s.bus(),gt,s.page,0x2000,400,1800,1400);};
            assert(!m.start(s.bus(),gt,s.page,1,400,1800,1400) && !m.submit(true));
            bool ok=start() && s.mhz==400 && !s.held && m.pollIdle() &&
                (++s.counter,m.pollIdle()) && m.state()==PowerMgmt::Resident &&
                m.submit(false) && m.submit(true) && m.submit(true) && s.held && s.mhz==1400 &&
                !m.suspend() && m.retire(true) && s.mhz==1400 && m.retire(true) &&
                !m.retire(true) && s.mhz==400 && m.retire(false) && m.suspend() && s.reset &&
                !m.submit(false) && start() && m.submit(true) && m.retire(true);
            if (!fail) { assert(ok); limit=s.step; }
            else assert(!ok && m.state()==PowerMgmt::Fault);
            assert(!s.held);
        }
        for (int over=0;over<2;over++) {
            Sim s{gt,0};
            PowerMgmt m;
            assert(!m.start(s.bus(),gt,s.page,8192,over?400:399,over?1801:1800,1400));
            assert(m.state()==PowerMgmt::Fault && !s.held && !s.ceiling);
        }
        for (int ready=0;ready<2;ready++) {
            Sim s{gt,0}; s.ready=ready;
            PowerMgmt m;
            assert(m.start(s.bus(),gt,s.page,8192,400,1800,1400)==ready);
            if (ready) for (int i=0;i<1000;i++) assert(m.pollIdle()==(i<999));
            else assert(s.ticks==1000);
            assert(m.state()==PowerMgmt::Fault && !s.held);
        }
    }
    puts("GT0 RC6 + GT1 MC6 SLPC boost, suspend/resume, transport failures and timeouts passed");
}
