#pragma once
#include <stdint.h>
namespace NmxTrace {
enum Field { Surface, Token, Enter, Deadline, Pending, Ready, Arm, Live, Frame, Phase, Miss, Steady, Cause, ProducerSeq, Marked, Settled, ProducerTid, Fields };
// Serialized by the existing surface lock. A collision drops attribution.
struct Mark {
    uint64_t sid, seq, begin, end, tid;
    bool matches(uint64_t surface, uint64_t enter) const {
        return sid == surface && seq && begin && end >= begin && enter && end >= enter;
    }
};
struct Row { uint64_t v[Fields]; };
enum Reason { None, Entry, Producer, Submission, Scan, Unknown, Reasons };
inline Reason classify(const Row &row) {
    const auto *v = row.v;
    const auto due = v[Deadline];
    if (!due || !v[Phase]) return Unknown;
    if (v[Enter] > due) return Entry;
    if (v[Miss]) return Producer;
    // Ready timestamps the worker returning, not the producer clearing pending.
    if (v[Ready] > due) return Unknown;
    if (v[Arm] > due) return Submission;
    if (!v[Arm] || !v[Live]) return Unknown;
    return v[Live] > due ? Scan : None;
}
// Writers serialized by gNmxAsLock. Readers skip a slot reused during copy.
template<unsigned Capacity> struct Ring {
    struct Slot { uint64_t stamp; Row row; } slots[Capacity];
    uint64_t end;
    void push(Row &row) {
        uint64_t n = __atomic_load_n(&end, __ATOMIC_RELAXED) + 1;
        auto &s = slots[n % Capacity];
        row.v[Token] = n;
        __atomic_store_n(&s.stamp, 0, __ATOMIC_SEQ_CST);
        for (unsigned i = 0; i < Fields; ++i) __atomic_store_n(&s.row.v[i], row.v[i], __ATOMIC_RELEASE);
        __atomic_store_n(&s.stamp, n, __ATOMIC_RELEASE);
        __atomic_store_n(&end, n, __ATOMIC_RELEASE);
    }
    bool read(uint64_t n, Row &row) const {
        const auto &s = slots[n % Capacity];
        if (!n || __atomic_load_n(&s.stamp, __ATOMIC_ACQUIRE) != n) return false;
        for (unsigned i = 0; i < Fields; ++i) row.v[i] = __atomic_load_n(&s.row.v[i], __ATOMIC_ACQUIRE);
        return __atomic_load_n(&s.stamp, __ATOMIC_ACQUIRE) == n;
    }
};
}
