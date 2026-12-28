// SPDX-License-Identifier: MIT
#pragma once
#include "GuCBoot.hpp"
#include "Takeover.hpp"
#if !defined(KERNEL) || XE_ALLOW_LIVE_HW_START
namespace xe::mtl {
// The trusted platform lease must outlive both this object and HardwareOwner.
// No discovery by probing holes in a live GGTT. map returns the full BAR0 GSM.
struct Apertures {
    void *ctx;
    bool (*map)(void *, XeMMIO &, volatile uint64_t *&);
    uint64_t (*map2)(void *);
    void (*close)(void *);
};
class ReservationOwner {
    Apertures bars{};
    Allocator memory{};
    Block copy{};
    XeMMIO io{};
    Window window{};
    Block pixels{};
    unsigned bytes=0;
    bool acquired=false;
public:
    GuCBoot boot;
    ReservationOwner() = default;
    ReservationOwner(const ReservationOwner &)=delete;
    bool XeReserveMTL7D55V1(Apertures, Allocator, uint32_t pci, uint16_t command,
                           const Takeover &, Block, const uint8_t *, unsigned);
    bool XeAcquireMTL7D55V1(uint8_t revision, Boot &);
    bool release();
};
}
#endif
