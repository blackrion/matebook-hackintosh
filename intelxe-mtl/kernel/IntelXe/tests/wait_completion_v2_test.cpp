// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <thread>
#include "../xe_completion_v2.hpp"
#include "../xe_tlbinval.h"
#include "../xe_tlbinring.h"
#include "../xe_wait_outcome.hpp"
using namespace xev2;

// Model the generation check at each possible publication boundary, including
// a deadline racing a publication while the client lock is dropped.
static void race(int at, bool irq, uint64_t timeout) {
    uint32_t gen=~0u, before=gen;
    bool done=false, slept=false;
    auto complete=[&](int stage) { if (stage==at) { done=true; ++gen; } };
    complete(0);
    if (!done && timeout) {
        complete(1); complete(2); complete(3);
        if (irq && gen==before) slept=true;
        complete(4); complete(5); complete(6);
    }
    assert(done==(at==0 || timeout!=0));
    assert(slept==(irq && timeout && at>=4));
    if (done) assert(gen==0);
}
static void segments(unsigned start, unsigned resume) {
    Completion gpu={}, irq={}, waiter={};
    gpu.event=GpuCompletion; gpu.result=0xffffff00; gpu.gpu[0]=gpu.result+start; gpu.vector=1000000;
    irq.event=IrqFenceObserved; irq.ns=2000000;
    waiter.event=Wait; waiter.resume=irq.ns+resume*1000;
    assert(reached(gpu.gpu[0],gpu.result));
    assert((gpu.gpu[0]-gpu.result==1100) != ((waiter.resume-irq.ns)==1100000));
}
int main() {
    for (int stage=0;stage<=6;++stage) for (bool irq:{false,true})
        for (auto deadline:{0,1000,2000000}) race(stage,irq,deadline);
    assert(waitFlags(true,false,true)==TimedOut && waitFlags(false,true,true)==Interrupted);
    assert(waitFlags(false,false,false)==NoIrq && !waitFlags(false,false,true));
    assert(singleJob(~0u,0,true,true) && !singleJob(0,2,false,false) && !singleJob(0,1,true,false));
    assert(irqQuality(2,1)==Multiple && irqQuality(1,1)==Unknown && (irqQuality(1,2)&Ambiguous));
    assert(reached(0,~0u) && !reached(~0u,0));
    segments(1100,50); segments(50,1100);
    Ring<Completion,4> ring={}; Completion r={}, out={};
    for (auto path:{Fifo,RingWrite,Arm,Mailbox,ExitNoop}) {
        r.event=path; ring.push(r);
        assert(ring.slots[(r.serial-1)%4].get(out) && out.event==path);
    }
    r.serial=1; assert(!ring.slots[0].put(r));
    ring.slots[1].stamp=3; ring.push(r);
    assert(ring.dropped==1 && !ring.slots[1].get(out));
    Slot<Completion> slot={};
    std::thread writer([&] { for (unsigned i=1;i<10000;i++) {
        Completion v={}; v.serial=i; v.gen=i; v.seq=~i; assert(slot.put(v));
    }});
    for (int i=0;i<10000;i++) if (slot.get(out)) assert(out.gen==out.serial && out.seq==~out.gen);
    writer.join();
    uint32_t words[32]={};
    // Two timing SRMs, two preparser words, PIPE_CONTROL, context SRM,
    // SDI, BBS, plus the actual optional in-ring semaphore encoder.
    assert(xeSemWaitGte(words,2*4+2+6+4+4+3,0x10000,7)==32);
    XeWait::Set any={}, all={};
    using O=XeWait::WaitOutcome;
    assert(!any.add(O::Failed,false) && any.add(O::Completed,false));
    assert(!all.add(O::Completed,true) && all.add(O::Failed,true));
    puts("wait_completion_v2_test OK");
}
