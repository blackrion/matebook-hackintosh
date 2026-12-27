// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;
struct Vertex { float4 position [[position]]; float2 uv; float4 tint; };
vertex Vertex graph_vs(uint id [[vertex_id]]) {
    float x = as_type<float>(0xbf000000u ^ (id << 31)) * 4.0f + 1.0f;
    float y = as_type<float>(0xbe800000u ^ ((id & 2u) << 30)) * 8.0f + 1.0f;
    return {float4(x,y,0.5f,1.0f),float2(0.5f+x*0.5f,0.5f-y*0.5f),float4(1.0f)};
}
fragment float4 graph_fs(Vertex in [[stage_in]], texture2d<float> src [[texture(0)]],
                         sampler nearest [[sampler(0)]]) {
    // Quantize explicitly so the blend unit sees exact destination codes.
    float4 color = src.sample(nearest,in.uv) * in.tint;
    uint3 rgb = uint3(color.rgb * 255.0f + 0.5f);
    uint3 codes = uint3(float3(rgb) * (1023.0f / 255.0f) + 0.5f);
    return float4(float3(codes) * (1.0f / 1023.0f), color.a);
}
