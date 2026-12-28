// SPDX-License-Identifier: MIT
#pragma once
#include "../XeGraphics/core/Lifecycle.hpp"
#include <cassert>
struct PowerSim {
    unsigned gt, failAt, step=0, ticks=0, mhz=0, ceiling=0;
    alignas(4096) uint32_t page[2048]{};
    uint32_t counter=~0u;
    bool ticking=false, gated=false, rc=false, strategy=false;
    bool held=false, ready=true, reset=false, ignore=false;
    bool ok() { return ++step != failAt; }
    xe::PowerIO bus() {
        return {this, [](void *p,unsigned gt,bool on) {
            auto &s=*(PowerSim*)p; assert(gt==s.gt && on!=s.held);
            if (!s.ok()) return false;
            s.held=on; return true;
        }, [](void *p,unsigned gt,const uint32_t *m,unsigned n) {
            auto &s=*(PowerSim*)p; assert(s.held && gt==s.gt);
            if (!s.ok()) return false;
            if (m[0]==0x3004) {
                assert(n==2 && m[1]==1 && s.strategy && s.gated==bool(gt));
                return s.rc=true;
            }
            assert(m[0]==0x3003 && n==4);
            if (m[1]==2) {
                assert(m[2]==0x2000 && !m[3] && s.page[0]==8192 && !s.page[1]);
                s.gated=s.rc=s.strategy=false;
                s.mhz=0;
                if (s.ready) s.page[1]=3;
            } else {
                assert(m[1]==0x602 && s.page[1]==3);
                if (m[2]==7) s.ceiling=m[3];
                else if (m[2]==26) { assert(m[3]==1); s.strategy=true; }
                else if (m[2]==28) { assert(!gt && m[3]<=1); s.ignore=m[3]; }
                else {
                    assert(m[2]==6 && m[3]<=s.ceiling);
                    assert(gt || s.ignore==(m[3]<800));
                    s.mhz=m[3];
                }
            }
            return true;
        }, [](void *p,unsigned gt,uint32_t op) {
            auto &s=*(PowerSim*)p; assert(s.held && gt==s.gt && op==0x5507);
            return s.reset=s.ok();
        }, [](void *p,uint32_t reg,uint32_t *val) {
            auto &s=*(PowerSim*)p;
            if (reg==(s.gt?0x138020u:0x138000u)) *val=(24u<<16)|108;
            else if (reg==0x13800c && !s.gt) *val=48;
            else {
                assert(reg==(s.gt?0x138048u:0x138108u));
                *val=s.counter;
            }
            return s.ok();
        }, [](void*,volatile uint32_t*,unsigned){}, [](void *p,unsigned us){
            assert(us==1000); auto &s=*(PowerSim*)p; ++s.ticks; if (s.ticking) ++s.counter;
        }, [](void *p,unsigned gt){
            auto &s=*(PowerSim*)p;
            assert(s.held && s.gt==gt && s.rc==!gt && !s.gated);
            return s.gated=s.ok();
        }};
    }
};

struct DualGT {
    PowerSim gt[2]={{0,0},{1,0}};
    xe::PowerLease lease{};
    DualGT() {
        lease.onOrdinal=2;
        lease.restoreMedia=[](void *p) {
            auto &media=*(PowerSim *)p;
            media.reset=false;
            return !media.held;
        };
        for (unsigned i=0;i<2;i++) {
            gt[i].ticking=true;
            lease.gt[i]={gt[i].bus(),gt[i].page,0x2000,400,1800,1400};
        }
    }
};
