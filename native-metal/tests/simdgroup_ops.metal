// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

kernel void simdgroup_ops(device const float *a [[buffer(0)]],
                          device const float *b [[buffer(1)]],
                          device float *out [[buffer(2)]],
                          uint i [[thread_position_in_grid]]) {
    out[i] = simd_sum(a[i]) + simd_shuffle_xor(b[i], 13);
}
