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
    // Optional signed Q16.16 payload from the trusted link owner during Save.
    int32_t ctm[9]{};
    unsigned coefficients=0;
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
    ColorPipeline scratch{}, previous{};
    State state=On;
    bool blocked=false, trainedBlank=false;
    bool staging() const { return state==Blank && !blocked && image.generation; }
public:
    uint64_t commits=0, failures=0, rollbacks=0;
    bool updateGamma(const void *data,unsigned count=1024,unsigned bits=16) {
        if (!staging()) return false;
        scratch=image.color;
        if (!scratch.stageGamma(data,count,bits)) return false;
        image.color=scratch;
        return true;
    }
    bool updateCTM(const int32_t *matrix,unsigned count) {
        return staging() && image.color.stageCTM(matrix,count);
    }
    bool restore(XeMMIO io) {
        if (state!=Blank || !image.generation) return false;
        if (image.color.restore(io,image.csc)) {
            ++commits;
            previous=image.color;
            return true;
        }
        ++failures;
        if (previous.restore(io,image.csc)) ++rollbacks;
        return false; // panel stays dark, keep the staged image for a retry
    }
    bool setPowerState(unsigned, Link);
    State current() const { return state; }
    bool running() const { return state==On && !blocked; }
};
}
