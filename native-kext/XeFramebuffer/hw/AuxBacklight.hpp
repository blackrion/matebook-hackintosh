// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeGraphics/hw/Hardware.hpp"

namespace xe {
// Serialized by the sleepable display owner, with DDI A power well held.
// Owner has configured matching source/sink rate and lanes. Source switches
// PHY levels and TPS, including return to normal symbols (pattern zero).
class AuxBacklight {
  public:
    enum Result { Ok, Invalid, Busy, Timeout, Nack, Deferred, Protocol, Training };
    using Source = bool (*)(void *, unsigned pattern, const uint8_t *, unsigned);
    explicit AuxBacklight(XeMMIO mmio) : io(mmio) {}
    Result read(uint32_t address, uint8_t *, unsigned);
    Result write(uint32_t address, const uint8_t *, unsigned);
    Result edid(uint8_t *block, unsigned blockIndex = 0);
    Result brightness(int percent, unsigned milliseconds);
    // Probe without writes. Only an explicit set may enable AUX brightness.
    Result slider(unsigned &index, bool set);
    Result resume();
    Result check(unsigned lanes);
    Result retrain(unsigned lanes, Source, void *);

  private:
    XeMMIO io;
    int saved = -1;
    Result adjust(unsigned &, bool set, unsigned scale, unsigned ms);
    Result transfer(unsigned, uint32_t, const uint8_t *, uint8_t *, unsigned);
};
} // namespace xe
