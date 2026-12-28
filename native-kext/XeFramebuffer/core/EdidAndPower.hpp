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
    // Stage planar RGB while dark. Restore writes the complete image before Light.
    bool updateGamma(const void *data) {
        if (!data || state!=Blank || blocked || !image.generation) return false;
        auto bytes=static_cast<const uint8_t *>(data);
        for (unsigned i=0;i<1024;++i) {
            uint32_t rgb=0;
            for (unsigned c=0;c<3;++c) {
                uint16_t v;
                __builtin_memcpy(&v,bytes+2*(1024*c+i),2);
                rgb=(rgb<<10)|((v*1023u+32767)/65535);
            }
            image.color.gamma[i]=rgb;
        }
        return true;
    }
    bool setPowerState(unsigned, Link);
    State current() const { return state; }
    bool running() const { return state==On && !blocked; }
};
}
