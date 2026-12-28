// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Lifecycle.hpp"
namespace xe {
// Single PCI MSI owner. Display handling runs on the same serialized loop.
struct Events {
    void *ctx;
    uint64_t (*stamp)(void *);
    void (*wake)(void *, uint64_t);
    void (*display)(void *, uint32_t);
    void *receiver = nullptr;
    void (*retired)(void *, uint64_t) = nullptr;
    bool (*media)(void *) = nullptr;
    void (*clients)(void *) = nullptr;
};
bool interrupt(XeMMIO, Graphics &, AddressSpace &, Events);
}
