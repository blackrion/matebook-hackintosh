// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

kernel void atomic_hist(device const uint *keys [[buffer(0)]],
                        device atomic_uint *bins [[buffer(2)]],
                        uint id [[thread_position_in_grid]]) {
    uint key = keys[id];
    atomic_fetch_add_explicit(bins + (key & 15), 1u, memory_order_relaxed);
    atomic_fetch_max_explicit(bins + 16, key, memory_order_relaxed);
    atomic_fetch_add_explicit(bins + 17, key, memory_order_relaxed);
}
