// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeFramebuffer/hw/DisplayEdges.hpp"
#include "../core/Lifecycle.hpp"
namespace xe {
// Single PCI MSI owner. Display handling runs on the same serialized loop.
struct Events {
    void *ctx;
    uint64_t (*stamp)(void *);
    void (*wake)(void *, uint64_t);
    DisplayEdges *display;
    void *receiver = nullptr;
    void (*retired)(void *, uint64_t) = nullptr;
    bool (*media)(void *) = nullptr;
    void (*clients)(void *,unsigned) = nullptr;
};
bool interrupt(XeMMIO, Graphics &, AddressSpace &, Events);
}
