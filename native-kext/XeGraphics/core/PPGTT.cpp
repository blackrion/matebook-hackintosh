// SPDX-License-Identifier: MIT
#include "PPGTT.hpp"
#include "Cache.h"

namespace xe {
bool PPGTT::valid(uint64_t address, unsigned bytes) {
    return (bytes == page || bytes == large) && !(address & (bytes - 1)) && address <= limit - bytes;
}

PPGTT::PPGTT(uint64_t rootPA) : base(rootPA) {
    static_assert(__builtin_offsetof(PPGTT,pool)==0 && __builtin_offsetof(PPGTT,commands)==capacity*page);
    static_assert(capacity<=64);
    if (valid(base, page) && base <= limit - sizeof(pool)-page) {
        allocated[0] = true;
        used = 1;
    }
}

uint64_t PPGTT::entry(uint64_t va, unsigned level) const {
    if (!used || va >= limit || level > 3) return 0;
    unsigned table = 0;
    for (unsigned l = 3; ; --l) {
        uint64_t e = pool[table].slot[index(va, l)];
        if (!e || l == level) return e;
        table = child(e);
    }
}

bool PPGTT::map(uint64_t va, uint64_t pa, unsigned bytes) {
    if (!used || !valid(va, bytes) || !valid(pa, bytes)) return false;
    unsigned table = 0;
    for (unsigned l = 3; l; --l) {
        auto &e = pool[table].slot[index(va, l)];
        if (!e) {
            // Once a branch is absent all levels below it will be new.
            if (capacity - used < l) return false;
            unsigned free = 1;
            while (allocated[free]) ++free;
            allocated[free] = true;
            ++used;
            dirty|=(1ull<<table)|(1ull<<free);
            e = (base + free * page) | flags;
        }
        table = child(e);
    }
    auto *leaves = &pool[table].slot[index(va, 0)];
    for (unsigned i = 0; i < bytes / page; ++i)
        if (leaves[i]) return false;
    dirty|=1ull<<table;
    for (unsigned i = 0; i < bytes / page; ++i)
        leaves[i] = (pa + i * page) | flags | (bytes == large ? ps64 : 0);
    return true;
}

// A VM cannot change while in flight. Flush each modified table once,
// before GuC registration/scheduling and the ring's TLB invalidation.
void PPGTT::publish() {
    while (dirty) {
        xeFlushLines(&pool[__builtin_ctzll(dirty)],page);
        dirty&=dirty-1;
    }
    xeFlushFence();
}
bool PPGTT::stage(const uint32_t *words,unsigned count) {
    if (staged || !count || count>page/4 || !map(batchVA,base+sizeof(pool),page)) return false;
    protectProgram(batchVA,page);
    __builtin_memset(&commands,0,page);
    __builtin_memcpy(&commands,words,count*4);
    xeFlushLines(&commands,page);
    staged=true;
    return true;
}
void PPGTT::unstage() {
    if (staged && unmap(batchVA,page)) staged=false;
}

// Only for newly imported 4 KiB leaves before the first publication.
void PPGTT::protectProgram(uint64_t va,unsigned bytes) {
    for (unsigned i=0;i<bytes;i+=page) {
        unsigned table=0;
        for (unsigned level=3;level;--level)
            table=child(pool[table].slot[index(va+i,level)]);
        pool[table].slot[index(va+i,0)]&=~2ull;
    }
}

bool PPGTT::unmap(uint64_t va, unsigned bytes) {
    if (!used || !valid(va, bytes)) return false;
    unsigned path[4] = {};
    for (unsigned l = 3; l; --l) {
        auto e = pool[path[l]].slot[index(va, l)];
        if (!e) return false;
        path[l - 1] = child(e);
    }
    auto *leaves = &pool[path[0]].slot[index(va, 0)];
    for (unsigned i = 0; i < bytes / page; ++i)
        if (!leaves[i] || bool(leaves[i] & ps64) != (bytes == large)) return false;
    dirty|=1ull<<path[0];
    for (unsigned i = 0; i < bytes / page; ++i) leaves[i] = 0;
    for (unsigned l = 0; l < 3; ++l) {
        for (auto e : pool[path[l]].slot) if (e) return true;
        allocated[path[l]] = false;
        --used;
        dirty|=1ull<<path[l+1];
        pool[path[l + 1]].slot[index(va, l + 1)] = 0;
    }
    return true;
}
}
