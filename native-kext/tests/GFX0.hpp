// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// XeTier3 25G342 boot 1, GFX0@2. The capture contains PCI metadata,
// not a Pipe A snapshot. GOP registers in Board/binding remain simulated.
namespace gfx0 {
constexpr uint16_t vendor=0x8086, device=0x7d55, subvendor=0x19e5, subsystem=0x3e71;
constexpr uint32_t primary=uint32_t(device)<<16 | vendor;
constexpr uint8_t revision=0x08;
constexpr uint64_t registryID=0x1000002d4ull;
constexpr uint64_t bar0=0x4018000000ull, bar2=0x4000000000ull;
constexpr uint64_t mmioBytes=16ull<<20, apertureBytes=256ull<<20;
static_assert(bar0==275280560128 && bar2==274877906944);
}
