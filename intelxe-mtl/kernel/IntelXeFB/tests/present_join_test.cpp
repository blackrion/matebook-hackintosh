// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "../IntelXeFrameTrace.h"
#include "../../../nullmoth/kexts/NVRM/accel/nmx_present_trace.hpp"
#include "../../../nullmoth/kexts/NVRM/accel/nmx_finish_route.h"
int main() {
    using namespace xft;
    IntelXeFrameTrace pipes[2]={};
    xev2::Ring<xev2::Fb> ring={};
    auto add=[&](unsigned pipe,unsigned frame,unsigned flags,uint64_t cookie,unsigned period=8) {
        Record r={}; r.pipe=pipe; r.hwFrame=frame; r.flags=flags; r.periodNs=period;
        pipes[pipe].addJoined(r,cookie,ring);
    };
    add(0,~0u,Scan,0); add(0,~0u,Present,11); add(0,~0u,Present,12);
    assert(ring.end==1 && pipes[0].last.seq==1);
    add(0,0,Present,13); add(0,0,Scan,0);
    xev2::Fb row;
    assert(ring.slots[1].get(row) && row.cookie==13 && !row.hwFrame && row.validPresent);
    assert(row.recordSeq==pipes[0].last.seq && row.epoch==1 && pipes[0].last.dhwPresent==1);
    add(1,0,Present,14); add(0,0,Present,15,9);
    assert(ring.slots[2].get(row) && row.pipe==1 && row.epoch==1);
    assert(ring.slots[3].get(row) && !row.pipe && row.epoch==2);
    unsigned i=1;
    for (auto flag : {Immediate,Home,Fault,Aborted,Timeout}) add(0,i++,Present|flag,16);
    add(0,7,Present,0); assert(ring.end==4);
    assert(!xev2::accepted(false,1,1,0,2) && !xev2::accepted(true,2,1,0,2));
    assert(!xev2::accepted(true,1,1,0,3) && !xev2::accepted(true,1,1,-1,2));
    assert(xev2::accepted(true,1,1,0,2));
    assert(nmxFinishRoute(true,0,2,true,1)==kNmxFinWorker);
    assert(nmxFinishRoute(true,0,2,false,1)==kNmxFinDirect);
    assert(nmxFinishRoute(false,0,2,false,1)==kNmxFinIgnore);
    NmxTrace::Mark mark={1,7,20,30,2};
    assert(mark.matches(1,25) && !mark.matches(257,25) && !mark.matches(1,31));
    puts("present_join_test OK");
}
