// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xev2 {
// Little endian. All CPU times are ns since boot. GPU times are raw ticks.
struct TraceHeaderV2 {
    uint32_t magic, version, headerBytes, recordBytes;
    uint32_t capacity, flags, timebaseNumer, timebaseDenom;
    uint64_t firstSeq, lastSeq, dropped, deviceEpoch;
};
struct Dependency {
    uint64_t serial, ns, transaction, ticket, sid, point, instance, layoutEpoch;
    uint64_t producer, consumer, client, sync;
    uint32_t slot, gen, seq, outSlot, outGen, outSeq, event, flags;
};
struct Completion {
    uint64_t serial, ns, queue, client, tid, begin, publish, notify, returned;
    uint64_t sleep, resume, reacquire, acquired, predicate, wakeBefore, wakeAfter;
    uint32_t gpu[4];
    uint32_t slot, gen, seq, event, flags, pid, id, guc, cls, mask, vector, result;
};
struct Nmx {
    uint64_t serial, cookie, token, sid, producer, tid, arm, live, marked, settled, status, kind;
};
struct Fb {
    uint64_t serial, cookie, epoch, recordSeq, pipe, hwFrame, validPresent, flags;
};
#define XE_V2_SIZE(T,N) static_assert(sizeof(T)==N && alignof(T)==8, #T)
XE_V2_SIZE(TraceHeaderV2,64);
XE_V2_SIZE(Dependency,128);
XE_V2_SIZE(Completion,192);
XE_V2_SIZE(Nmx,96);
XE_V2_SIZE(Fb,64);
#undef XE_V2_SIZE
enum Event : uint32_t { Import=1, Collect, Exec, Ready, Fifo, RingWrite, Arm, Mailbox, ExitNoop,
    IrqEngine, IrqFenceObserved, GpuCompletion, Wait, Register, Retire, WakePublish };
enum Flags : uint32_t { Unknown=1, Multiple=2, Ambiguous=4, Satisfied=8, SameQueue=16,
    TimedOut=32, Interrupted=64, Unrelated=128, Fallback=256, Deadline=512, InRing=1024, Tlb=2048, TimeoutRace=4096, NoIrq=8192 };
inline uint32_t irqQuality(unsigned count, uint32_t distance) {
    return count>1 ? Multiple : Unknown | (distance==1 ? 0u : Ambiguous);
}
inline bool singleJob(uint32_t previous, uint32_t seq, bool armed, bool timedSlot) {
    return previous+1==seq && (!armed || timedSlot);
}
inline uint32_t waitFlags(bool timeout, bool interrupted, bool irq) {
    return (timeout?TimedOut:0u) | (interrupted?Interrupted:0u) | (irq?0u:NoIrq);
}
inline bool reached(uint32_t done, uint32_t target) { return int32_t(done-target)>=0; }
inline bool accepted(bool pending, uint64_t expected, uint64_t cookie, int status, int kind) {
    return pending && cookie && expected==cookie && !status && kind==2;
}
// Never spin on a preempted writer. A delayed reservation cannot overwrite a newer serial.
template<class T> struct Slot {
    uint64_t stamp, words[sizeof(T)/8];
    bool put(const T &r) {
        uint64_t old=__atomic_load_n(&stamp,__ATOMIC_ACQUIRE);
        if ((old&1) || (old>>1)>=r.serial || !__atomic_compare_exchange_n(&stamp,&old,
                r.serial*2+1,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) return false;
        for (unsigned i=0;i<sizeof(T)/8;++i) {
            uint64_t w;
            __builtin_memcpy(&w,(const char*)&r+i*8,8);
            __atomic_store_n(words+i,w,__ATOMIC_RELEASE);
        }
        __atomic_store_n(&stamp,r.serial*2,__ATOMIC_RELEASE);
        return true;
    }
    bool get(T &r) const {
        uint64_t a=__atomic_load_n(&stamp,__ATOMIC_ACQUIRE);
        if (!a || (a&1)) return false;
        for (unsigned i=0;i<sizeof(T)/8;++i) {
            uint64_t w=__atomic_load_n(words+i,__ATOMIC_ACQUIRE);
            __builtin_memcpy((char*)&r+i*8,&w,8);
        }
        return a==__atomic_load_n(&stamp,__ATOMIC_ACQUIRE) && r.serial==(a>>1);
    }
};
template<class T,unsigned N=256> struct Ring {
    uint64_t end, dropped, epoch;
    Slot<T> slots[N];
    void push(T &r) {
        r.serial=__atomic_add_fetch(&end,1ull,__ATOMIC_RELAXED);
        if (!slots[(r.serial-1)%N].put(r)) __atomic_fetch_add(&dropped,1ull,__ATOMIC_RELAXED);
    }
    // Stream a fixed-size snapshot without allocating on the kernel stack. Gaps are zero rows.
    template<class Out> int dump(Out out) const {
        uint64_t n=__atomic_load_n(&end,__ATOMIC_ACQUIRE);
        TraceHeaderV2 h={0x32564558,2,64,sizeof(T),N,0,1,1,n>N?n-N+1:uint64_t(n!=0),n,
            __atomic_load_n(&dropped,__ATOMIC_RELAXED),__atomic_load_n(&epoch,__ATOMIC_ACQUIRE)};
        int err=out(&h,sizeof h);
        for (unsigned i=0;!err && i<N;++i) {
            T r={};
            if (!slots[i].get(r) || r.serial<h.firstSeq || r.serial>n) r={};
            err=out(&r,sizeof r);
        }
        return err;
    }
};
}
