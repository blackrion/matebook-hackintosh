// SPDX-License-Identifier: MIT
#pragma once
#include "../core/Lifecycle.hpp"

namespace xe {
struct Block {
    void *ref, *cpu;
    uint64_t pa, length;
};
// Pin reserves the exact backing. With Boot::prepare, publish all PTEs
// together after reset. Otherwise pin must establish visibility itself.
enum class CacheMode { Default, Inhibit, WriteCombine };
struct Allocator {
    void *ctx;
    bool (*map)(void *, XeMMIO &);
    void (*unmap)(void *);
    Block (*alloc)(void *, unsigned, CacheMode);
    void (*drop)(void *, Block);
    bool (*pin)(void *, Block, uint32_t);
    void (*unpin)(void *, Block, uint32_t);
};
class XeHardwareOwner {
    Allocator ops{};
    Block fw{}, pool{}, ct{};
    bool ctPinned = false;
    bool mapped = false, pinned = false;
public:
    XeMMIO io{};
    Boot boot{};
    AddressSpace *space = nullptr;
    XeHardwareOwner() = default;
    XeHardwareOwner(const XeHardwareOwner &) = delete;
    ~XeHardwareOwner() { release(); }
    AddressSpace *clientSpace(unsigned);
    bool acquire(Allocator, Boot);
    void release();
};
#ifdef KERNEL
struct KernelMemory {
    Bar0 bar;
    IOService *provider;
    void *context;
    bool (*pin)(void *, Block, uint32_t);
    void (*unpin)(void *, Block, uint32_t);
    Allocator allocator();
};
#endif
}
