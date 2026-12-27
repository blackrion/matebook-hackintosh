// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

kernel void write_2d(texture2d<float, access::write> target [[texture(0)]],
                     uint2 xy [[thread_position_in_grid]]) {
    float4 color = float4(xy.x, xy.y, xy.x ^ xy.y, 255u) * (1.0f / 255.0f);
    target.write(color, xy);
}
