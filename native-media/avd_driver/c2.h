// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

struct c2_region {
    const char *name;
    uint64_t va;
    size_t bytes;
    void *cpu;
};

// Synchronous bind/teardown only. The caller owns all USERPTRs throughout.
bool c2_bind(const struct c2_region *, size_t);
