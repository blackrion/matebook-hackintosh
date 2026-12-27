// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Args {
    device const float *src [[id(0)]];
    device float *dst [[id(1)]];
    uint count [[id(2)]];
    float scale [[id(3)]];
};
kernel void arg_scale(constant Args &args [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    if (i < args.count) args.dst[i] = args.src[i] * args.scale;
}
static float4 pattern(uint3 p) {
    return float4(p.x*4, p.y*4, 16+32*p.z, 255) / 255.0f;
}
kernel void volume_write(texture3d<float,access::write> dst [[texture(0)]], uint3 p [[thread_position_in_grid]]) {
    dst.write(pattern(p),p);
}
kernel void cube_write(texturecube<float,access::write> dst [[texture(0)]], uint3 p [[thread_position_in_grid]]) {
    dst.write(pattern(p),p.xy,p.z);
}
vertex float4 quad_vs(uint i [[vertex_id]]) {
    return float4(float(i & 1) * 2 - 1, 1 - float(i >> 1) * 2, 0.5f, 1);
}
fragment float4 volume_fs(float4 pos [[position]], texture3d<float> src [[texture(0)]], sampler s [[sampler(0)]]) {
    uint2 xy=uint2(pos.xy);
    uint3 p=uint3(xy & 63u, (xy.x>>6)+4*((xy.y>>6)&1));
    float4 c=src.sample(s,(float3(p)+0.5f)/float3(64,64,8));
    return xy.y<128 ? c : src.read(p);
}
fragment float4 cube_fs(float4 pos [[position]], texturecube<float> src [[texture(0)]], sampler s [[sampler(0)]]) {
    uint2 xy=uint2(pos.xy);
    uint face=(xy.x>>6)+4*((xy.y>>6)&1);
    face=face>=6 ? face-6 : face;
    uint2 p=xy & 63u;
    float2 uv=(float2(p)+0.5f)/32.0f-1.0f;
    float u=uv.x, v=uv.y;
    float3 d=face==0 ? float3(1,-v,-u) : face==1 ? float3(-1,-v,u) :
             face==2 ? float3(u,1,v) : face==3 ? float3(u,-1,-v) :
             face==4 ? float3(u,-v,1) : float3(-u,-v,-1);
    float4 c=src.sample(s,d);
    return xy.y<128 ? c : src.read(p,face);
}
