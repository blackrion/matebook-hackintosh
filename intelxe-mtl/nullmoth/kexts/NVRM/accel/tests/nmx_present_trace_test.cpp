#include "../nmx_present_trace.hpp"
#include <assert.h>
#include <thread>
using namespace NmxTrace;
int main() {
    Row r{};
    assert(classify(r) == Unknown);
    r.v[Phase] = 1; r.v[Deadline] = 100; r.v[Enter] = 101;
    r.v[Pending] = r.v[Miss] = 1;
    assert(classify(r) == Entry);
    r.v[Enter] = 100;
    assert(classify(r) == Producer);
    r.v[Miss] = 0; r.v[Ready] = 101; r.v[Arm] = 105;
    assert(classify(r) == Unknown);
    r.v[Pending] = 0;
    assert(classify(r) == Unknown);
    r.v[Pending] = 1; r.v[Phase] = 0;
    assert(classify(r) == Unknown);
    r.v[Phase] = 1;
    r.v[Ready] = 100; r.v[Arm] = 101;
    assert(classify(r) == Submission);
    r.v[Arm] = 100;
    assert(classify(r) == Unknown);
    r.v[Live] = 101;
    assert(classify(r) == Scan);
    r.v[Live] = 100;
    assert(classify(r) == None);
    Ring<8> ring{};
    auto write = [&] {
        for (unsigned i = 1; i <= 50000; ++i) {
            r.v[Surface] = i * 7; r.v[Frame] = i * 11;
            ring.push(r);
        }
    };
    std::thread writer(write);
    Row out{};
    for (unsigned i = 1; i <= 50000; ++i) if (ring.read(i, out)) {
        assert(out.v[Token] == i && out.v[Surface] == i * 7 && out.v[Frame] == i * 11);
    }
    writer.join();
    assert(!ring.read(49992, out) && ring.read(49993, out) && ring.read(50000, out));
}
