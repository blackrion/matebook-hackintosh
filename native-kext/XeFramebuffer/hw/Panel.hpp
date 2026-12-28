// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/hw/Hardware.hpp"

namespace xe {
// Pipe A only. The link owner supplies the measured pixel clock, an
// established SST mode, watermarks and a pinned Tile4 mapping.
struct IdleWindow {
    // Revalidate on each idle window after link training/modeset/resume.
    bool psr2Ready, sinkConfigured, fencesDone, clean, auxIdle, fixedRefresh;
    bool dmcLoaded, watermarks, wellsReleased, wakeBudget;
    unsigned dc; // 0, 5, 6
};
class Panel {
    XeMMIO io;
    struct State { uint32_t ctl, stride, size, pos, offset, color, surface; };
    State saved{};
    uint32_t frame = 0, target = 0;
    bool pending = false, restoring = false;
    void program(State);
    bool requested = false, entered = false;
    unsigned dcRequest = 0;
public:
    unsigned exitTimeouts=0, compressionBlocks=0;
    enum class Result { Idle, Pending, Latched, Restoring, Restored, Fault };
    explicit Panel(XeMMIO mmio) : io(mmio) {}
    Panel(const Panel &) = delete;
    bool idle(const IdleWindow &);
    bool activity();
    bool psrRequested() const { return requested; }
    unsigned dcRequested() const { return dcRequest; }
    enum class FBC { Active, Blocked10Bit, NeedsValidation };
    FBC compression();
    // Caller has verified a different, pinned plane through SURFLIVE.
    void disarm() { pending=restoring=false; }
    bool arm(uint32_t address, uint32_t pitch, bool dpt, uint32_t pixelKHz, unsigned hz=120, unsigned bpc=10);
    uint32_t frameCount() const { return io.read(0x70040); }
    bool linear(uint32_t address, unsigned hz, bool &armed);
    Result vblank(bool expired);
};
}
