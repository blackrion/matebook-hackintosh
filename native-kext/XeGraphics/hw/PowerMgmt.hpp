// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
// One instance per GT, serialized by its owner. Callbacks must be bounded.
// forcewake waits for ACK. CT waits for a matching successful G2H reply.
// page is an exclusive coherent GGTT mapping, synchronized by sync().
struct PowerIO {
    void *ctx;
    bool (*forcewake)(void *, unsigned, bool);
    bool (*ct)(void *, unsigned, const uint32_t *, unsigned);
    bool (*mmioSend)(void *, unsigned, uint32_t);
    bool (*read)(void *, uint32_t, uint32_t *);
    void (*sync)(void *, volatile uint32_t *, unsigned);
    void (*delayUs)(void *, unsigned);
    bool (*gateIdle)(void *, unsigned);
};
class PowerMgmt {
public:
    enum State { Cold, Active, Idle, Resident, Suspended, Fault };
    State state() const { return phase; }
    // After suspend the owner must reboot GuC and restore CT before start.
    bool start(PowerIO, unsigned gt, volatile uint32_t *page, uint32_t ggtt,
               uint32_t floorMHz, uint32_t ceilingMHz, uint32_t boostMHz);
    bool submit(bool interactive);
    bool retire(bool interactive);
    bool pollIdle();
    bool suspend();
private:
    State phase = Cold;
    PowerIO io{};
    unsigned id = 0, jobs = 0, foreground = 0, polls = 0;
    uint32_t low = 0, high = 0, sample = 0, efficient = 0;
    bool held = false;
    bool wake();
    bool idle();
    bool param(uint32_t, uint32_t);
    bool setFloor(uint32_t);
    bool fault();
    uint32_t residency() const { return id ? 0x138048 : 0x138108; }
};
}
