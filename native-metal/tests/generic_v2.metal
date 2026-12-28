// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Wide {
    float4 pos [[position]];
    float2 a, b, c, d, e;
    float2 f [[flat]];
#ifdef EIGHT
    float2 g, h;
#endif
};
vertex Wide fetch(uint i [[vertex_id]], uint instance [[instance_id]],
                  texture2d<float> source [[texture(2)]], sampler s [[sampler(1)]]) {
    float x=float(i&1), y=float(i>>1);
    float4 t=source.sample(s,float2(.5f),level(0.f));
    return {float4(x+float(instance)-1,1-2*y,.25f,1),
            t.rg,t.gb,t.ba,t.ar,float2(x,y),float2(instance,x)
#ifdef EIGHT
            ,t.br,t.ga
#endif
    };
}
struct Four {
    float4 a [[color(0)]], b [[color(1)]], c [[color(2)]], d [[color(3)]];
};
fragment Four shade(Wide in [[stage_in]]) {
    float2 a=in.a;
#ifdef EIGHT
    a=float2(in.g.y,in.h.x);
    a+=float2(in.a.x-in.g.y,in.a.y-in.h.x)*.5f;
#endif
    return {float4(a,in.b.y,1),float4(in.c,in.d.y,1),
            float4(in.f.x,in.e.x>.5f ? 1.f : 0.f,in.e.y>.5f ? 1.f : 0.f,1),
            float4(in.b.x,in.d.x,in.c.x,1)};
}

#ifdef EIGHT
enum { spacing=128 };
#else
enum { spacing=32 };
#endif
constant uint kBias [[function_constant(3)]];
kernel void reduce(device uint *out [[buffer(7)]],uint lane [[thread_position_in_threadgroup]],
                   uint group [[threadgroup_position_in_grid]]) {
    threadgroup uint data[64*spacing];
    uint slot=lane*spacing+(group&(spacing-1));
    data[slot]=group+lane+kBias;
    for (uint stride=32;stride;stride>>=1) {
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (lane<stride) data[slot]+=data[slot+stride*spacing];
    }
    if (!lane) out[group]=data[slot];
}

#ifndef EIGHT
vertex float4 cover(uint i [[vertex_id]]) {
    return float4(float(i & 1)*2-1,1-float(i>>1)*2,.5f,1);
}
fragment float4 mixed(float4 p [[position]], texture2d_array<float> a [[texture(0)]],
                      texture3d<float> b [[texture(1)]], texturecube<float> c [[texture(2)]],
                      sampler s [[sampler(0)]]) {
    uint2 xy=uint2(p.xy);
    float2 uv=(float2(xy&63u)+.5f)/64.f;
    float r=a.sample(s,uv,xy.x>>6).r;
    float g=b.sample(s,float3(uv,(float(xy.y>>6)+.5f)/4)).g;
    float blue=c.sample(s,float3(xy.x<128 ? 1.f : -1.f,0,0)).b;
    return float4(r,g,blue,1);
}
#endif
