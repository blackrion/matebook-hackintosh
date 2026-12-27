// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

vertex float4 edge_vs(uint i [[vertex_id]]) {
    return float4(i == 1 ? 0.625f : -0.75f, i == 2 ? -0.25f : 0.75f, 0.5f, 1);
}
fragment float4 edge_fs() { return float4(1); }

vertex float4 resolve_vs(uint i [[vertex_id]]) {
    return float4(float(i & 1) * 2 - 1, 1 - float(i >> 1) * 2, 0.5f, 1);
}
fragment float4 resolve_fs(float4 p [[position]], texture2d_ms<float> src [[texture(0)]]) {
    uint2 xy = uint2(p.xy);
    return (src.read(xy,0) + src.read(xy,1) + src.read(xy,2) + src.read(xy,3)) * 0.25f;
}

struct GlassVertex { float4 p [[position]]; float2 texcoord0; float2 texcoord1; };
vertex GlassVertex glass_vs(uint i [[vertex_id]]) {
    float2 uv = float2(i & 1,i >> 1);
    return {float4(uv * float2(2,-2) + float2(-1,1), 0.5f, 1), uv, uv};
}

struct SDFVertex { float4 p [[position]]; float2 sdf_uv; float2 src_uv; };
vertex SDFVertex sdf_vs(uint i [[vertex_id]]) {
    float2 uv = float2(i & 1,i >> 1);
    return {float4(uv * float2(2,-2) + float2(-1,1), 0.5f, 1), uv, uv};
}
