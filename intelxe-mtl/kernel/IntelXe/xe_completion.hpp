#pragma once
#include <stdint.h>

namespace XeCompletion {
// One writer per slot at a time. Drop collisions without waiting. Payload
// words are atomic too: a reader may overlap reuse even after checking stamp.
enum Field { Slot, Generation, Seq, Submit, Wait, IrqCandidate, Observed, Returned, Tid, Count };
struct Row { uint64_t v[Count]; };
struct Cell {
    uint64_t stamp;
    Row data;
    bool put(uint64_t n, const Row &r) {
        uint64_t old = __atomic_load_n(&stamp, __ATOMIC_RELAXED);
        if (!n || n <= old || n == UINT64_MAX ||
            !__atomic_compare_exchange_n(&stamp, &old, UINT64_MAX, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return false;
        for (unsigned i = 0; i < Count; ++i) __atomic_store_n(&data.v[i], r.v[i], __ATOMIC_RELEASE);
        __atomic_store_n(&stamp, n, __ATOMIC_RELEASE);
        return true;
    }
    bool get(uint64_t n, Row &r) const {
        if (!n || n == UINT64_MAX || __atomic_load_n(&stamp, __ATOMIC_ACQUIRE) != n) return false;
        for (unsigned i = 0; i < Count; ++i) r.v[i] = __atomic_load_n(&data.v[i], __ATOMIC_ACQUIRE);
        return __atomic_load_n(&stamp, __ATOMIC_ACQUIRE) == n;
    }
};
constexpr unsigned Capacity = 1024;
struct Trace {
    Cell submitted[Capacity], waits[Capacity];
    uint64_t serial, end, irq, dropped;
    static unsigned index(uint32_t slot, uint32_t seq) { return (slot * 131u + seq) % Capacity; }
    void submit(uint32_t slot, uint32_t gen, uint32_t seq, uint64_t at) {
        Row row = {{slot, gen, seq, at}};
        if (!submitted[index(slot, seq)].put(__atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED), row))
            __atomic_fetch_add(&dropped, 1, __ATOMIC_RELAXED);
    }
    void complete(Row r) {
        auto *v = r.v;
        const auto &cell = submitted[index(uint32_t(v[Slot]), uint32_t(v[Seq]))];
        Row sub;
        if (cell.get(__atomic_load_n(&cell.stamp, __ATOMIC_ACQUIRE), sub) &&
            v[Slot] == sub.v[Slot] && v[Generation] == sub.v[Generation] && v[Seq] == sub.v[Seq] &&
            sub.v[Submit] <= v[Observed]) v[Submit] = sub.v[Submit];
        // Engine user interrupts carry no fence identity. Only expose an
        // interval candidate. Never count it as a proven causal wakeup.
        if (!v[Submit] || v[IrqCandidate] < v[Submit] || v[IrqCandidate] < v[Wait] ||
            v[IrqCandidate] > v[Observed]) v[IrqCandidate] = 0;
        const auto n = __atomic_add_fetch(&end, 1, __ATOMIC_RELAXED);
        if (!waits[n % Capacity].put(n, r)) __atomic_fetch_add(&dropped, 1, __ATOMIC_RELAXED);
    }
};
extern Trace trace;
}
