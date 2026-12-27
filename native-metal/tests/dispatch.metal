// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

using operation = float(float, float);
[[visible]] float add_values(float x, float y) { return x+y; }
[[visible]] float subtract_values(float x, float y) { return x-y; }

kernel void dispatch_visible(device const float *a [[buffer(0)]],
                             device const float *indices [[buffer(1)]],
                             device float *out [[buffer(2)]],
                             visible_function_table<operation> table [[buffer(3)]],
                             uint gid [[thread_position_in_grid]]) {
    out[gid] = table[uint(indices[gid])](a[gid], 3.5f);
}
