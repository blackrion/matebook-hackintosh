// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

vertex float4 hdr_vs(uint id [[vertex_id]]) {
    float x = as_type<float>(0xbf800000u ^ (id << 31));
    float y = as_type<float>(0xbf800000u ^ ((id & 2u) << 30));
    return float4(x,y,0.5f,1.0f);
}

fragment float4 hdr_fs(float4 pos [[position]], texture2d<float> src [[texture(0)]],
                       sampler linearMip [[sampler(0)]]) {
    float2 uv = pos.xy / 256.0f;
    float4 a = src.sample(linearMip,uv,level(0.0f));
    float4 b = src.sample(linearMip,uv,level(1.0f));
    float4 c = src.sample(linearMip,uv + 0.5f/64.0f,level(0.0f));
    float4 d = src.sample(linearMip,uv,level(0.5f));
    return float4(a.r,b.r,c.r,d.r);
}
