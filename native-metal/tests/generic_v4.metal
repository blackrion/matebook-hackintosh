// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;
struct Inputs {
    float2 pos [[attribute(0)]];
    float4 color [[attribute(1)]];
    float2 h [[attribute(2)]];
    float4 k [[attribute(3)]];
    int4 a [[attribute(4)]];
    uint4 b [[attribute(5)]];
    float3 c [[attribute(6)]];
    float4 d [[attribute(7)]];
};
struct Raster { float4 position [[position]]; float2 uv; };
vertex Raster streams(Inputs in [[stage_in]]) {
    float2 shift=in.color.xy+in.h+in.k.xy+float2(in.a.xy)+float2(in.b.xy)+in.c.xy+in.d.xy;
    return {float4(in.pos,0,1),shift};
}
struct Targets {
    float4 a [[color(0)]], b [[color(1)]], c [[color(2)]], d [[color(3)]];
};
fragment Targets filters(Raster in [[stage_in]], texture2d<float> t [[texture(0)]],
                         depth2d<float> depth [[texture(1)]], sampler repeatS [[sampler(0)]],
                         sampler mirrorS [[sampler(1)]], sampler borderS [[sampler(2)]],
                         sampler depthS [[sampler(3)]]) {
    float2 uv=in.position.xy/256.f+in.uv;
    float a=t.sample(repeatS,uv).r;
    float b=t.sample(mirrorS,uv).r;
    float c=t.sample(borderS,uv).r;
    float d=depth.sample_compare(depthS,float2(.5f),.5f);
    return {float4(a,0,0,.5f),float4(0,b,0,0),float4(0,0,c,1),float4(d,d,d,1)};
}
