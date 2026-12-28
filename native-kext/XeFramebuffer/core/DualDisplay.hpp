// SPDX-License-Identifier: MIT
#pragma once
#include "Display.hpp"
#include "FbCounters.hpp"

namespace xe {
// Offline model. One serialized event stream per pipe. No shared modeset lock.
class ExternalPipe {
public:
    enum State { Detached, Debouncing, Rejected, Active };
    enum Port { DP, HDMI };
    struct Mode { unsigned width, height, clockKHz; };
    static constexpr uint64_t debounceNs=50000000; // simulation parameter
private:
    State state=Detached;
    Port port=DP;
    uint64_t edge=0, generation=0, pending=0;
    bool high=false, allocated=false;
    Mode mode{};
public:
    void hpd(Port, bool, uint64_t);
    bool settle(uint64_t, const uint8_t *, unsigned, bool linkReady);
    bool queueFlip(uint64_t id);
    bool complete(uint64_t epoch, uint64_t id);
    uint64_t epoch() const { return generation; }
    State status() const { return state; }
    unsigned resources() const { return unsigned(allocated)+unsigned(pending!=0); }
    Mode timing() const { return mode; }
};

class InternalPipe {
    DisplayPipe pipe;
    FbCounters &bank;
    PanelMode mode{};
    uint64_t lastNs=0, lastSequence=0, peak=0;
public:
    explicit InternalPipe(FbCounters &c) : bank(c) {}
    bool setRefresh(unsigned hz) {
        if (pipe.pending() || (hz!=120 && hz!=60)) return false;
        mode.hz=hz;
        return true;
    }
    bool queueFlip(uint64_t id,uint64_t target) { return pipe.enqueueFlip(mode,id,target); }
    bool produced(uint64_t id) { return pipe.produced(id); }
    uint64_t vblank(uint64_t sequence,uint64_t ns);
    uint64_t peakJitterNs() const { return peak; }
    unsigned pending() const { return pipe.pending(); }
};

class PanelPolicy {
public:
    enum Format { RGB10A2, BGRA8Opaque };
    enum Choice { Off, PSR2, FbcCandidate };
private:
    Choice selected=Off;
public:
    Choice update(Format format,bool selectiveUpdate,bool sinkReady,bool fbcReady);
    Choice current() const { return selected; }
};
}
