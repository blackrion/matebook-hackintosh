// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Vertex {
    float4 position [[position]];
    float2 uv;
    float4 tint;
};

vertex Vertex tex_vs(uint id [[vertex_id]]) {
    float x = as_type<float>(0xbf000000u ^ (id << 31));
    float y = as_type<float>(0xbe800000u ^ ((id & 2u) << 30));
    return {float4(x, y, 0.5f, 1.0f), float2(x + 0.5f, y + 0.25f),
            float4(1.0f, 0.5f, 1.0f, 1.0f)};
}

fragment float4 tex_fs(Vertex in [[stage_in]], texture2d<float> src [[texture(0)]],
                       sampler nearest [[sampler(0)]]) {
    return src.sample(nearest, in.uv) * in.tint;
}
