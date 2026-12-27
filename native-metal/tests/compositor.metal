// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Layer {
    float4 affine; // scale.xy, translation.zw
    float4 tint;
};
struct Vertex {
    float4 position [[position]];
    float2 uv;
    float4 tint;
};

vertex Vertex composite_vs(uint id [[vertex_id]], constant Layer &layer [[buffer(0)]]) {
    float x = as_type<float>(0xbf000000u ^ (id << 31));
    float y = as_type<float>(0xbe800000u ^ ((id & 2u) << 30));
    float2 p = float2(x, y) * layer.affine.xy + layer.affine.zw;
    return {float4(p, 0.5f, 1.0f), float2(x + 0.5f, y + 0.25f), layer.tint};
}

fragment float4 composite_fs(Vertex in [[stage_in]], texture2d<float> src [[texture(0)]],
                            sampler nearest [[sampler(0)]], constant float4 &clip [[buffer(1)]]) {
    float4 color = src.sample(nearest, in.uv) * in.tint;
    float2 p = in.position.xy;
    return (p.x >= clip.x && p.y >= clip.y && p.x < clip.z && p.y < clip.w)
        ? color : float4(0);
}
