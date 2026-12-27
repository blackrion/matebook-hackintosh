// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;
constant bool kUseAlt [[function_constant(0)]];
constant float kScale [[function_constant(1)]];
constant int kBias [[function_constant(9)]];
constant uint kMask [[function_constant(27)]];

kernel void specialize(device float *out [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    uint x = kUseAlt ? (i ^ kMask) : i;
    float y = float(x) * kScale;
    if (is_function_constant_defined(kBias)) y += float(kBias);
    out[i] = y;
}
