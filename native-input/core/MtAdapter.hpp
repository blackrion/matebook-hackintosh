// SPDX-License-Identifier: MIT
#pragma once
#include "Typing.hpp"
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
    const Typing *typing=nullptr;
    uint64_t window=250000;
    Finger previous[16]{};
    uint16_t active=0, edgeHeld=0;
    bool button=false, deliveryFailed=false;
    uint64_t lastUs=0;
    uint16_t lastScan=0;
    bool tailPending=false;
    bool finishLift();
    bool send(const Gxtp7863Report &,uint64_t nowUs);
public:
    // Read on the same serialized work loop as update/expire.
    unsigned typingOnlyFrames=0, timeoutReleases=0, liftTails=0;
    explicit MtAdapter(EventSink output) : sink(output) {}
    void bindTyping(const Typing &clock,uint64_t windowUs=250000) {
        typing=&clock;
        window=windowUs;
    }
    bool update(const Gxtp7863Report &, uint64_t nowUs);
    bool release();
    bool expire(uint64_t nowUs);
};
}
