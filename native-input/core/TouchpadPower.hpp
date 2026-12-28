// SPDX-License-Identifier: MIT
#pragma once
#include "GpioInt73.hpp"
#include "HidOverI2C.hpp"
#include "MtAdapter.hpp"

namespace flmh {
// All entry points require the same serialized work loop. Times in monotonic us.
class TouchpadPower {
public:
    enum class State { off, resetting, streaming, fault };
    TouchpadPower(GpioInt73 &pin,HidOverI2C &device,MtAdapter &events)
        : gpio(pin),hid(device),mt(events) {}
    State state() const { return phase; }
    bool setPowerState(bool on,uint64_t nowUs);
    // The synchronous descriptor and ON delay precede RESET on real hardware.
    void resetIssued(uint64_t nowUs) { resetStart=windowStart=nowUs; }
    bool interrupt(unsigned irq,uint64_t nowUs);
    unsigned irqClaimed() const { return claimed; }
    bool timer(uint64_t nowUs);
private:
    GpioInt73 &gpio;
    HidOverI2C &hid;
    MtAdapter &mt;
    State phase=State::off;
    uint64_t resetStart=0, windowStart=0;
    unsigned claims=0, claimed=0;
    bool fault();
};
}
