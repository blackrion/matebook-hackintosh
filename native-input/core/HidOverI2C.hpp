// SPDX-License-Identifier: MIT
#pragma once
#include "LpssI2C.hpp"
#include "Gxtp7863Report.hpp"

namespace flmh {
class HidOverI2C {
public:
    enum class State { cold, resetting, streaming, asleep, fault };
    struct Descriptor {
        uint16_t words[15]{};
        bool valid=false, resetDone=false;
        const char *step="cold";
    };
    struct InputStats {
        unsigned decodeFailures=0,rawFlags=0,contactXY=0,rawActive=0;
    } input{};
    void clearDiagnostics() { desc={}; }
    const Descriptor &diagnostics() const { return desc; }
    explicit HidOverI2C(LpssI2C &controller) : bus(controller) {}
    bool wake();
    bool interrupt(); // called by the owner on GPIO 73
    void resetTimedOut() { if (phase==State::resetting) fail(); }
    bool sleep();
    bool quiet() { return bus.quiet(); }
    State state() const { return phase; }
    const Gxtp7863Report &last() const { return report; }
    const uint8_t *descriptor() const { return phase==State::streaming ? bytes : nullptr; }
    static bool frame(const uint8_t *p, size_t available, size_t &payload);
private:
    Descriptor desc{};
    bool command(uint8_t value,uint8_t opcode);
    LpssI2C &bus;
    State phase=State::cold;
    Gxtp7863Report report{};
    uint8_t bytes[665]{};
    bool fail();
    bool feature(uint8_t id);
};
}
