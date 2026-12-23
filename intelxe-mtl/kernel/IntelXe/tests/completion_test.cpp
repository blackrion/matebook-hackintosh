#include "../xe_completion.hpp"
#include "../../../nullmoth/kexts/NVRM/accel/nmx_present_trace.hpp"
#include <cassert>
#include <thread>
#include <atomic>

using namespace XeCompletion;
static Trace records;
int main() {
    Row out = {};
    Row wait = {{4, 5, 6, 0, 11, 12, 13, 14, 15}};
    records.submit(4, 5, 6, 10);
    auto capture = [&] {
        records.complete(wait);
        assert(records.waits[records.end % Capacity].get(records.end, out));
    };
    capture();
    assert(out.v[Submit] == 10 && out.v[IrqCandidate] == 12);
    for (auto irq : {10, 14}) {
        wait.v[IrqCandidate] = irq;
        capture();
        assert(!out.v[IrqCandidate]);
    }
    wait.v[IrqCandidate] = 12;
    records.submit(4, 6, 6, 10);
    capture();
    assert(!out.v[Submit] && !out.v[IrqCandidate]);
    records.submit(4, 5, 6 + Capacity, 10);
    capture();
    assert(!out.v[Submit]);
    records.submit(4, 5, 6, 16);
    for (unsigned i = 0; i < Capacity; ++i) capture();
    assert(!out.v[Submit] && !records.waits[1].get(1, out));
    Cell cell = {};
    cell.stamp = UINT64_MAX;
    assert(!cell.put(1, wait) && !cell.get(UINT64_MAX, out));
    cell.stamp = 0;
    assert(cell.put(2, wait) && !cell.put(1, wait));
    std::atomic<bool> done(false);
    std::thread writer([&] {
        for (uint64_t n = 3; n < 50000; ++n) {
            Row r;
            for (auto &v : r.v) v = n;
            assert(cell.put(n, r));
        }
        done = true;
    });
    while (!done) {
        auto n = __atomic_load_n(&cell.stamp, __ATOMIC_ACQUIRE);
        if (n > 2 && cell.get(n, out)) for (auto v : out.v) assert(v == n);
    }
    writer.join();
    NmxTrace::Mark mark = {2, 3, 5, 9, 6};
    assert(mark.matches(2, 9) && !mark.matches(2, 10) && !mark.matches(258, 8));
    mark.end = 0;
    assert(!mark.matches(2, 1));
    mark.end = 4;
    assert(!mark.matches(2, 1));
    NmxTrace::Ring<2> ring = {};
    NmxTrace::Row row = {}, copy = {};
    row.v[NmxTrace::Settled] = 9;
    row.v[NmxTrace::ProducerSeq] = 3;
    ring.push(row);
    assert(ring.read(1, copy) && copy.v[NmxTrace::Settled] == 9 && copy.v[NmxTrace::ProducerSeq] == 3);
    ring.push(row);
    ring.push(row);
    assert(!ring.read(1, copy));
}
