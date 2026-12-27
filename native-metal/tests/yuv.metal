// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

vertex float4 yuv_vs(uint id [[vertex_id]]) {
    float x = as_type<float>(0xbf800000u ^ (id << 31));
    float y = as_type<float>(0xbf800000u ^ ((id & 2u) << 30));
    return float4(x,y,0.5f,1.0f);
}

fragment float4 yuv_fs(float4 pos [[position]], texture2d<float> luma [[texture(0)]],
                       texture2d<float> chroma [[texture(1)]], sampler point [[sampler(0)]]) {
#ifdef NM_OLED
    float2 uv = pos.xy / float2(2880.0f,1920.0f);
#else
    float2 uv = pos.xy / 256.0f;
#endif
#ifdef NM_COMPOSE
    float3 bg = luma.sample(point,uv,level(0.0f)).rgb;
    float4 fg = chroma.sample(point,uv,level(0.0f));
    return float4(bg+(fg.rgb-bg)*fg.a,1.0f);
#else
    float y = luma.sample(point,uv,level(0.0f)).r;
    float2 c = chroma.sample(point,uv,level(0.0f)).rg;
#if P010
    // x420 stores the ten-bit code in bits 15:6. Convert to 8-bit code units.
    constexpr float scale = 65535.0f / 256.0f;
    constexpr float4 matrix = float4(1.4746f,-0.164553127f,-0.571353127f,1.8814f);
#else
    constexpr float scale = 255.0f;
    constexpr float4 matrix = float4(1.5748f,-0.187324273f,-0.468124273f,1.8556f);
#endif
    y = (y*scale-16.0f)/219.0f;
    c = (c*scale-128.0f)/224.0f;
    return float4(y+matrix.x*c.y,y+matrix.y*c.x+matrix.z*c.y,y+matrix.w*c.x,1.0f);
#endif
}
