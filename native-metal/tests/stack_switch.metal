// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

kernel void stack_switch(device const float *a [[buffer(0)]],
                         device const float *b [[buffer(1)]],
                         device float *out [[buffer(2)]],
                         uint i [[thread_position_in_grid]]) {
    float x = a[i], y = b[i];
    float4 v = float4(x, y, x + y, x - y);
    float4 w = select(v, v.wzyx, v < float4(512, 256, 1536, 0));
    float table[4] = {w.x, w.y, w.z, w.w};
    float t = table[(i >> 2) & 3];
    switch (i & 7) {
    case 0: t = t * x; break;
    case 2: t = t + y; break;
    case 5: t = t * y; break;
    default: t = t - x; break;
    }
    out[i] = t;
}
