// SPDX-License-Identifier: MIT
#pragma once
#include "Gxtp7863Report.hpp"

namespace flmh {
struct Finger {
    unsigned index;
    int x, y; // IOFixed
    bool touch;
    unsigned changes;
};
struct Collection {
    Finger children[10]; // disjoint old and new ID sets
    unsigned count, changes;
    int x, y;
    bool touch, button;
    uint16_t scan;
    uint64_t nowUs;
};
struct EventSink {
    enum class Mode { digitizer, mt2 };
    void *context;
    bool (*emit)(void *, const Collection &);
    Mode mode=Mode::digitizer;
};

class MtAdapter {
    EventSink sink;
    Finger previous[16]{};
    struct Origin { uint16_t x,y; } origin[16]{};
    uint16_t active=0, pending=0;
    bool button=false;
    uint64_t lastUs=0;
    uint16_t lastScan=0;
    bool send(const Gxtp7863Report &,uint64_t nowUs);
public:
    explicit MtAdapter(EventSink output) : sink(output) {}
    bool update(const Gxtp7863Report &, uint64_t nowUs);
    bool release();
    bool expire(uint64_t nowUs);
};
}
