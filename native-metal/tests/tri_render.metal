// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Vertex { float4 position [[position]]; };

vertex Vertex tri_vs(uint id [[vertex_id]]) {
    // Flip the sign bits of -0.5 and -0.25 for vertices 1 and 2 respectively.
    float x = as_type<float>(0xbf000000u ^ (id << 31));
    float y = as_type<float>(0xbe800000u ^ ((id & 2u) << 30));
    return {float4(x, y, 0.5f, 1.0f)};
}

fragment float4 tri_fs(Vertex in [[stage_in]]) {
    return float4(1.0f, in.position.x / 256.0f, 0.5f, 1.0f);
}
