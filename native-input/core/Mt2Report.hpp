// SPDX-License-Identifier: MIT
#pragma once
#include "MtAdapter.hpp"

namespace flmh {
// Path-only 25G342 profile. One batch must be accepted or rejected atomically.
struct Mt2Report {
    static constexpr unsigned header=22, stride=22;
    uint8_t bytes[header+10*stride]{};
    unsigned size=0;
    uint8_t mouse[8]{2}; // companion ID 2, zero relative motion
    bool buttonChanged=false;
};
struct Mt2Sink {
    void *context;
    bool (*emit)(void *,const Mt2Report &);
};
class Mt2Encoder {
    Mt2Sink output;
    uint64_t elapsedUs=0, milliseconds=0;
    uint16_t scan=0;
    uint8_t sequence=0;
    uint64_t lastUs=0;
    struct Path { int16_t x,y; uint8_t identity; };
    Path previous[17]{}; // GXTP path ID + 1, committed after delivery
    bool initialized=false;
    bool encode(const Collection &);
public:
    explicit Mt2Encoder(Mt2Sink sink) : output(sink) {}
    EventSink sink() {
        return {this,[](void *p,const Collection &f) {
            return static_cast<Mt2Encoder *>(p)->encode(f);
        },EventSink::Mode::mt2};
    }
};
}
