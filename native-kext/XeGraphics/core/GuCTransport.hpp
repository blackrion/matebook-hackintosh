// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace xe {
// Serialized host model of the CT descriptor and HXG dwords. H2G pads to
// a contiguous packet, G2H may straddle the end. One slot stays vacant.
struct CTB {
    static constexpr unsigned size = 512;
    enum Result { ok, empty, full, invalid, broken };
    uint32_t words[size]{}, head = 0, tail = 0, status = 0;
    Result put(const uint32_t *hxg, unsigned count, uint16_t fence, bool h2g);
    Result get(uint32_t *hxg, unsigned capacity, unsigned &count, uint16_t &fence, bool h2g);
    void reset() { head = tail = status = 0; }
};

class GuCPhysCT;
class GuCTransport {
    GuCPhysCT *physical = nullptr;
public:
    enum State { idle, registered, enabling, ready, running };
    void attach(GuCPhysCT &ct) { physical = &ct; }
    CTB h2g, g2h;
    bool registerLRC(uint16_t id, uint32_t ggtt, unsigned gucClass);
    bool enable(uint64_t deadline);
    bool receive();
    bool schedule(uint64_t token, uint64_t deadline);
    bool retire(uint64_t token);
    bool expire(uint64_t now);
    void reset();
    uint64_t runningToken() const { return phase==running ? lastToken : 0; }
    State state() const { return phase; }
    uint64_t doorbells() const { return notifications; }
    uint64_t resets() const { return recoveries; }
private:
    void resetContext();
    bool send(const uint32_t *, unsigned);
    State phase = idle;
    uint16_t context = 0;
    uint64_t notifications = 0, recoveries = 0, due = 0, lastToken = 0;
};
}
