// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;
struct Factors { float scale, bias; };
[[max_total_threads_per_threadgroup(64)]] kernel void weighted(device const float *a [[buffer(2)]], device const float *b [[buffer(7)]],
                     device float *out [[buffer(13)]], constant Factors &f [[buffer(30)]],
                     uint i [[thread_position_in_grid]]) {
    out[i]=a[i]*f.scale+b[i]+f.bias;
}
kernel void channels(texture2d<float,access::read> a [[texture(3)]],
                     texture2d<float,access::read> b [[texture(7)]],
                     texture2d<float,access::write> dst [[texture(12)]],
                     uint2 xy [[thread_position_in_grid]]) {
    float4 u=a.read(xy), v=b.read(xy);
    dst.write(float4(u.r,v.g,u.b,1),xy);
}
struct Input { float4 p [[attribute(0)]]; float2 uv [[attribute(1)]]; };
struct Raster { float4 p [[position]]; float2 uv; };
vertex Raster project(Input in [[stage_in]], constant float4 &scale [[buffer(9)]]) {
    return {in.p*scale,in.uv};
}
fragment float4 overlay(Raster in [[stage_in]], constant float4 &tint [[buffer(9)]],
                        texture2d<float> a [[texture(2)]],texture2d<float> b [[texture(5)]],
                        sampler s [[sampler(1)]]) {
    float4 u=a.sample(s,in.uv),v=b.sample(s,in.uv);
    return float4(u.r,v.g,u.b,1)*tint;
}
vertex Raster planes(uint i [[vertex_id]]) {
    float z=float(i/3); i=i%3;
    return {float4(float(i&1)*4-1,float(i&2)*2-1,0.25f+0.5f*z,1),float2(z,0)};
}
struct Pair { float4 a [[color(0)]]; float4 b [[color(1)]]; };
[[early_fragment_tests]] fragment Pair split(Raster in [[stage_in]]) {
    float v=in.uv.x;
    float x=in.p.x<121 ? 1.f : 0.f;
    float y=in.p.y<87 ? 1.f : 0.f;
    return {float4(1-v,v,x,1),float4(v,1-v,y,1)};
}
