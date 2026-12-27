// SPDX-License-Identifier: MIT
#pragma once
#include "ColorPipeline.hpp"
#include "Display.hpp"
namespace xe {
struct PanelEDID {
    uint32_t clockKHz=0;
    bool parse(const uint8_t *, unsigned);
};
struct PowerImage {
    PanelMode mode;
    ColorPipeline color;
    uint32_t csc=0;
    uint64_t generation=0;
};
class DisplayPower {
public:
    enum State : unsigned { Sleep, Blank, On };
    enum Step { Save, ExitPSR, StopFlips, Dark, Down, Train, Restore, FreshLatch, Light };
    struct Link {
        void *ctx;
        // FreshLatch returns only after the producer fence and PLANE_SURFLIVE
        // match a newly rendered frame. The panel remains dark until Light.
        bool (*step)(void *, Step, PowerImage &);
    };
private:
    PowerImage image{};
    State state=On;
    bool blocked=false;
public:
    bool setPowerState(unsigned, Link);
    State current() const { return state; }
    bool running() const { return state==On && !blocked; }
};
}
