// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

kernel void slm_reduce(device const float *input [[buffer(0)]],
                       device float *output [[buffer(2)]],
                       uint lane [[thread_position_in_threadgroup]],
                       uint group [[threadgroup_position_in_grid]]) {
    threadgroup float shared[64];
    shared[lane] = input[group * 64 + lane];
    for (uint stride = 32; stride; stride >>= 1) {
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (lane < stride) shared[lane] += shared[lane + stride];
    }
    if (!lane) output[group] = shared[0];
}
