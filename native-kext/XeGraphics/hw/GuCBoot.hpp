// SPDX-License-Identifier: MIT
#pragma once
#include "MTL.hpp"
namespace xe::mtl {
// Serialized exclusive lease. The caller retains the scanout until a different
// surface is live. Owner drops CSS/CT before release of the remaining slots.
// Stamp page cache line 0 belongs to Family2. Line 1 is the RCS token.
class GuCBoot {
    Window window{};
    XeMMIO io{};
    Allocator memory{};
    Block blocks[Count]{};
    uint32_t priv=0, upload=0, tail=0;
    uint64_t root=0;
    uint8_t revision=0;
    bool active=false, unsafe=false;
    bool reserve(Slot, unsigned);
    bool prepare(uint64_t);
public:
    GuCBoot() = default;
    GuCBoot(const GuCBoot &)=delete;
    bool acquire(XeMMIO, Allocator, Window, Block pixels, const uint8_t *, unsigned, uint8_t, Boot &);
    bool pin(Block, uint32_t);
    void unpin(Block, uint32_t);
    bool stop();
    bool release();
    // Explicit retry only after the owner re-establishes exclusive control.
    bool retryStop() {
        if (!unsafe || !active) return false;
        unsafe=false;
        return stop();
    }
    bool quarantined() const { return unsafe; }
    uint32_t scanout() const { return active && !unsafe ? window.address(DPT) : 0; }
    Block stamps() const { return blocks[StampPage]; }
    uint64_t stage(uint64_t pml4, uint64_t token);
};
}
