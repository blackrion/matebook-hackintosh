// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeFramebuffer/hw/DisplayEdges.hpp"
#include "Family.hpp"
// Filled synchronously by the attached framebuffer. The accelerator holds
// a service reference until the IRQ workloop and Family2 are stopped.
struct DisplayLink {
    IOFramebuffer *fb = nullptr;
    void (*interrupt)(IOFramebuffer *, xe::DisplayEdges) = nullptr;
    void (*produced)(IOFramebuffer *, uint64_t) = nullptr;
    uint16_t initialPMCSR = 0xffff;
    uint32_t gopDpa = 0;
    void (*status)(IOFramebuffer *,bool,bool) = nullptr;
};
