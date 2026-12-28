// SPDX-License-Identifier: MIT
#pragma once

namespace xe {
// Family2 25G342 IOAccelTask::init (38e78..38e93) retains the actual
// allocators. Sharing these objects also shares every VA reservation.
template<class Range> Range *newTaskRange(unsigned index) {
    Range *r=Range::withRange(0,4096,16,Range::kLocking);
    if (!r) return nullptr;
    const unsigned bytes=index ? 0x70000000u:0x7fff0000u;
    r->deallocate(index ? 0x80000000u:0x10000u,bytes);
    if (r->getFreeCount()!=bytes) { r->release(); return nullptr; }
    return r;
}

template<class Range, class Create> auto newUserTask(Create create) {
    Range *ranges[2]={newTaskRange<Range>(0),newTaskRange<Range>(1)};
    auto task=ranges[0] && ranges[1] ? create(ranges):nullptr;
    for (auto r:ranges) if (r) r->release();
    return task;
}
}
