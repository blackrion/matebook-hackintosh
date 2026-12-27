// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/hw/Hardware.hpp"

namespace xe {
// Pipe A only. The link owner supplies the measured pixel clock, an
// established 10-bit SST mode, watermarks and a pinned Tile4 mapping.
class Panel {
    XeMMIO io;
    struct State { uint32_t ctl, stride, size, pos, offset, color, surface; };
    State saved{};
    uint32_t frame = 0, target = 0;
    bool pending = false, restoring = false;
    void program(State);
public:
    enum class Result { Idle, Pending, Latched, Restoring, Restored, Fault };
    explicit Panel(XeMMIO mmio) : io(mmio) {}
    Panel(const Panel &) = delete;
    bool arm(uint32_t address, uint32_t pitch, bool dpt, uint32_t pixelKHz);
    Result vblank(bool expired);
};
}
