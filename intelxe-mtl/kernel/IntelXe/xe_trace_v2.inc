// SPDX-License-Identifier: MIT
// Included after seqnoOf. No queue or client pointer survives the calling lock.
#include "xe_completion_v2.hpp"
extern int gJobTime;
namespace xev2 {
Ring<Completion, 1024> completions;
Ring<Dependency, 1024> dependencies;
static uint64_t ids;
static uint64_t nextId() { return __atomic_add_fetch(&ids,1ull,__ATOMIC_RELAXED); }
static bool enabled() { return __builtin_expect(gJobTime && !gXePlat->isDgfx,0); }
static uint64_t clientId(XeClientState *c) {
    if (!c->traceId) c->traceId=nextId(); // client lock
    return c->traceId;
}
struct Meta {
    uint64_t serial, queue, client, epoch;
    uint32_t slot, gen, pid, id, guc, cls, mask, phys, gt, seq, baseline, reserved;
};
static Slot<Meta> queues[kSlots], active[16];
static uint64_t observed[16];
static uint64_t identity(uint32_t slot, uint32_t gen) { return (uint64_t(gen)<<32)|slot; }
static void registerQueue(XeQueue *q, XeClientState *c, uint32_t id) {
    Meta m={};
    m.serial=nextId(); m.slot=q->slot; m.gen=q->gen; m.queue=identity(m.slot,m.gen);
    m.epoch=__atomic_load_n(&completions.epoch,__ATOMIC_ACQUIRE);
    m.client=c?clientId(c):0; m.pid=uint32_t(q->pid); m.id=id; m.guc=q->gucId;
    // INTR_IDENTITY uses HW class (4 is OTHER, 5 is COMPUTE), not GuC class.
    m.cls=q->eng->gucClass==4 ? 5u : q->eng->gucClass;
    m.mask=q->logicalMask; m.phys=q->eng->phys; m.gt=!!q->eng->gt;
    queues[m.slot].put(m);
}
static void retire(uint32_t slot) {
    Meta m={}; m.serial=nextId(); queues[slot].put(m);
}
static void fill(Completion &r, const Meta &m) {
    r.slot=m.slot; r.gen=m.gen; r.queue=m.queue; r.client=m.client; r.pid=m.pid;
    r.id=m.id; r.guc=m.guc; r.cls=m.cls; r.mask=m.mask;
}
static void emit(XeQueue *q, uint32_t seq, Event event, uint64_t begin=0, uint64_t publish=0,
                 uint64_t notify=0, uint32_t result=0, uint32_t flags=0) {
    Completion r={}; r.ns=nowNs(); r.event=event; r.seq=seq; r.flags=flags;
    Meta m;
    if (queues[q->slot].get(m) && m.gen==q->gen) fill(r,m);
    else { r.slot=q->slot; r.gen=q->gen; r.flags|=Unknown; }
    r.begin=begin; r.publish=publish; r.notify=notify; r.returned=r.ns; r.result=result;
    r.tid=thread_tid(current_thread()); completions.push(r);
}
// Sample before publication. Only the latest outstanding target per hash slot is retained.
static void sample(XeQueue *q, uint32_t seq) {
    Meta m;
    if (!queues[q->slot].get(m) || m.gen!=q->gen) return;
    m.serial=nextId(); m.seq=seq; m.baseline=seqnoOf(q->slot);
    active[q->slot%16].put(m);
}
static void dependency(Event event, uint64_t tx, const XeFence &f, XeClientState *c,
                       XeSyncobj *so, uint32_t flags, uint64_t sid=0, uint64_t ticket=0) {
    if (f.slot==~0u && !f.gen && !f.seqno) return;
    Dependency d={}; d.ns=nowNs(); d.event=event; d.transaction=tx; d.flags=flags;
    d.slot=f.slot; d.gen=f.gen; d.seq=f.seqno; d.point=f.point; d.client=clientId(c);
    if (!so->traceId) so->traceId=nextId(); // SyncGuard
    d.sync=so->traceId; d.sid=sid; d.ticket=ticket;
    if (f.slot<kSlots) d.producer=identity(f.slot,f.gen);
    dependencies.push(d);
}
}
// Workloop only. No queue lookup, MMIO or lock. A seqno observation is never
// evidence that the target generated this interrupt, even with one candidate.
void xeObserveIrqV2(uint64_t entered, uint32_t cls, uint32_t inst, uint32_t vec) {
    using namespace xev2;
    if (!enabled()) return;
    Completion r={}; r.ns=nowNs(); absolutetime_to_nanoseconds(entered,&r.begin);
    r.cls=cls; r.id=inst; r.vector=vec;
    r.event=IrqEngine; r.flags=Unknown; completions.push(r);
    Meta hit={}; unsigned count=0;
    for (unsigned i=0;i<16;++i) {
        Meta m;
        if (!active[i].get(m) || m.cls!=cls || m.phys!=inst || !m.mask || (m.mask&(m.mask-1)) ||
            m.epoch!=__atomic_load_n(&completions.epoch,__ATOMIC_ACQUIRE) ||
            __atomic_load_n(observed+i,__ATOMIC_RELAXED)>=m.serial || gSlotGen[m.slot]!=m.gen ||
            gSlotBanGen[m.slot]==m.gen || reached(m.baseline,m.seq)) continue;
        const uint32_t done=seqnoOf(m.slot);
        if (!reached(done,m.seq) || gSlotGen[m.slot]!=m.gen || gSlotBanGen[m.slot]==m.gen ||
            __atomic_load_n(&active[i].stamp,__ATOMIC_ACQUIRE)!=2*m.serial) continue;
        __atomic_store_n(observed+i,m.serial,__ATOMIC_RELAXED);
        hit=m; ++count;
    }
    if (!count) return;
    r.event=IrqFenceObserved; r.ns=nowNs();
    r.flags=irqQuality(count,hit.seq-hit.baseline);
    if (count==1) { fill(r,hit); r.seq=hit.seq; }
    completions.push(r);
}
