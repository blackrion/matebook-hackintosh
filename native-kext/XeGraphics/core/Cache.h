// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// 7D55 system memory, 64-byte cache lines. Publish CPU writes before
// exposing the tail to GuC. A compiler or release fence alone cannot
// write back dirty WB lines to a UC command streamer.
static inline void xeFlushLines(const void *address,unsigned bytes) {
    uintptr_t first=(uintptr_t)address;
    for (uintptr_t p=first&~(uintptr_t)63;p<first+bytes;p+=64)
        __asm__ volatile("clflush (%0)" :: "r"(p) : "memory");
}
static inline void xeFlushFence(void) {
    __asm__ volatile("mfence" ::: "memory");
}
