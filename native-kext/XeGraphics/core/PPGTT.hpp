// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace xe {
struct TablePage { uint64_t *cpu; uint64_t pa; void *ref; };
struct PageSource {
    void *ctx;
    TablePage (*allocate)(void *);
    void (*drop)(void *,TablePage);
};
class PPGTT {
public:
    static constexpr uint64_t limit = 1ULL << 48;
    static constexpr uint32_t batchVA=0xfe0000;
    static constexpr unsigned page = 4096, large = 65536;
    explicit PPGTT(uint64_t rootPA,PageSource source=PageSource());
    ~PPGTT();
    PPGTT(const PPGTT &)=delete;
    PPGTT &operator=(const PPGTT &)=delete;
    bool map(uint64_t va, uint64_t pa, unsigned bytes);
    bool unmap(uint64_t va, unsigned bytes);
    uint64_t entry(uint64_t va, unsigned level = 0) const;
    uint64_t root() const { return used ? base : 0; }
    unsigned tables() const { return used; }

private:
    // MTL PAT index 3 (WB 1-way coherent), present, writable. PS64
    // is a hint on all 16 adjacent leaves, never a large PDE.
    friend class AddressSpace;
    void protectProgram(uint64_t,unsigned);
    static constexpr uint64_t flags = (3ULL << 3) | 3, ps64 = 1ULL << 8;
    struct Table { uint64_t slot[512]; };
    static_assert(sizeof(Table) == page);
    // Root and M1 snapshot are pinned together by the owner. Lower levels
    // are independent DMA pages with CPU-only child pointers.
    struct Node {
        TablePage page{};
        Node **children=nullptr;
        unsigned count=0;
    };
    Table rootPage{};
    // Contiguous DMA pool, one kernel-owned, GPU read-only batch per VM.
    Table commands{};
    bool staged=false;
    Node top{};
    PageSource source;
    uint64_t next=0;
    Node *create(bool branch);
    void release(Node *);
    void prune(Node **,unsigned,uint64_t);
    bool stage(const uint32_t *,unsigned);
    void unstage();
    void publish();
    unsigned used = 0;
    uint64_t base;
    static unsigned index(uint64_t va, unsigned level) { return (va >> (12 + 9 * level)) & 511; }
    static bool valid(uint64_t address, unsigned bytes);
};
}
