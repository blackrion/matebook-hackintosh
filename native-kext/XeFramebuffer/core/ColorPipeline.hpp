// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/hw/Hardware.hpp"
namespace xe {
// Display 14 Pipe A. RGB LUT input is planar unsigned 16-bit, CTM signed Q16.16.
struct ColorPipeline {
    uint32_t gamma[1024], degamma[131], matrix[6], gammaMode, planeColor;
    bool stageCTM(const int32_t *,unsigned);
    bool stageGamma(const void *,unsigned,unsigned);
    bool restore(XeMMIO, uint32_t savedCSC) const;
    static uint16_t coefficient(int32_t q);
    void encode(const uint16_t (*rgb)[1024], const uint32_t *linear, const int32_t *ctm,
                uint32_t bootMode);
};
}
