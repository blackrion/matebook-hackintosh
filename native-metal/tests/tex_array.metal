// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

kernel void array_write(texture2d_array<float, access::write> dst [[texture(0)]],
                        uint3 p [[thread_position_in_grid]]) {
    float4 c = float4(p.x * 2, p.y * 2, 32 + 64 * p.z, 255);
    dst.write(c * (1.0f / 255.0f), p.xy, p.z);
}
vertex float4 array_vs(uint i [[vertex_id]]) {
    return float4(float(i & 1) * 2 - 1, 1 - float(i >> 1) * 2, 0.5f, 1);
}

constant bool kUseAlt [[function_constant(0)]];
constant float kScale [[function_constant(1)]];
fragment float4 array_fs(float4 pos [[position]], texture2d_array<float> src [[texture(0)]],
                         sampler s [[sampler(0)]]) {
    uint2 xy = uint2(pos.xy);
    uint slice = (xy.x >> 7) + 2 * (xy.y >> 7);
    float2 uv = (float2(xy & 127u) + 0.5f) / 128.0f;
    float4 c = src.sample(s, uv, slice);
    if (kUseAlt) c.rgb = c.bgr;
    return float4(c.rgb * kScale, 1);
}
