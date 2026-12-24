#include "../nmx_v3_admission.hpp"
#include <cassert>
#include <cstdio>
#include <thread>
using namespace NmxV3;

struct Request {
    unsigned sid, plane, format, width, height, pitch, cpp;
    uint64_t bytes;
    bool task, owner, descriptor;
};
int main() {
    History h = {};
    Stats stats = {};
    uint64_t expected[Count] = {};
    auto expect = [&](Reason actual, Reason want, unsigned sid = 1) {
        assert(actual == want);
        if (actual != Ok) {
            stats.reject(actual, sid);
            ++expected[want];
            assert(stats.last == ((uint64_t(want) << 32) | sid));
        }
        for (unsigned i = 0; i < Count; ++i) assert(stats.counts[i] == expected[i]);
    };
    const Surface first = {0, 64, 16, 256, 1, 0x42475241};
    Surface s = first;
    assert(!h.contains(s));
    h.note(s);
    h.note(s);
    assert(h.next == 1);
    expect(conflict(false, h.check(s), false), Presented);
    expect(conflict(true, h.check(s), true), Scan);
    ++s.trace;
    expect(conflict(false, h.check(s), false), Ok);
    expect(conflict(true, h.check(s), false), Scan);
    expect(conflict(false, h.check(s), true), Resource);
    s.width = 32;
    expect(h.check(s), Ok);
    h.note(s);
    assert(h.contains(s));
    for (unsigned i = 2; i <= 8; ++i) {
        auto other = s;
        other.sid = i;
        other.trace = i;
        h.note(other);
    }
    assert(!h.contains(first) && h.contains(s));
    auto ninth = s;
    ninth.sid = 9;
    ninth.trace = 9;
    h.note(ninth);
    assert(!h.contains(s) && h.contains(ninth));
    expect(h.check(s), Presented); // eviction cannot revoke HOST exclusion
    s.trace = 10;
    expect(h.check(s), Ok);
    for (unsigned i = 1; i <= 25; ++i) {
        auto other = s;
        other.sid += 256 * i;
        other.trace += i;
        h.note(other);
    }
    s.sid += 256 * 16;
    s.trace += 16;
    expect(h.check(s), HistoryUnavailable, s.sid);
    s.trace = 36;
    expect(h.check(s), Ok);

    const Request good = {1, 0, first.format, 64, 16, 256, 4, 4096, true, false, false};
    auto p = good;
    expect(request(p, true), Ok);
    expect(request(p, false), Disabled);
    p.task = false; expect(request(p, true), BadRequest);
    p = good; p.sid = 0; expect(request(p, true), BadRequest, 0);
    p = good; p.owner = true; expect(request(p, true), BadRequest);
    p = good; p.descriptor = true; expect(request(p, true), BadRequest);
    p = good; p.plane = 1; expect(request(p, true), Plane);
    p = good; p.cpp = 8; expect(request(p, true), Format);
    p = good; p.format = 0; expect(request(p, true), Format);
    p.format = 0x52474241; expect(request(p, true), Ok);
    p = good; s = first;
    auto check = [&]() { return validate(p, s, true, p.bytes, 0, 0, 4); };
    expect(check(), Ok);
    expect(validate(p,s,false,0,0,0,4), Descriptor);
    expect(validate(p,s,true,4095,0,0,4), Length);
    expect(validate(p,s,true,4096,1,0,4), Offset);
    expect(validate(p,s,true,4096,0,1,4), Plane);
    expect(validate(p,s,true,4096,0,0,2), Format);
    p.bytes = 4095; expect(check(), Alignment);
    p = good; ++s.format; expect(check(), Format);
    s = first; ++s.width; expect(check(), Geometry);
    s = first; ++s.height; expect(check(), Geometry);
    s = first; ++s.pitch; expect(check(), Geometry);
    s = first; ++s.sid; expect(check(), Geometry);
    s = first; s.pitch = p.pitch = 0; expect(check(), Geometry);
    s.pitch = p.pitch = 255; expect(check(), Bounds);
    s.pitch = p.pitch = 257; expect(check(), Bounds);
    s = first; p = good; p.bytes = 0; expect(check(), Bounds);
    for (auto r : {BadVersion, BadRelease, Lookup, FamilyLock, ScanLock}) expect(r, r, 0xffffffffu);
    for (unsigned i = 1; i < Count; ++i) assert(stats.counts[i]);
    Stats raced = {};
    auto writer = [&](Reason r) { for (int i=0; i<10000; ++i) raced.reject(r, ~unsigned(r)); };
    std::thread a(writer, Scan), b(writer, Presented);
    a.join(); b.join();
    assert(raced.counts[Scan] == 10000 && raced.counts[Presented] == 10000);
    assert(uint32_t(raced.last) == ~uint32_t(raced.last >> 32));
    puts("nmx_v3_admission_test OK");
}
