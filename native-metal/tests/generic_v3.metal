// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

fragment float4 paint() { return float4(.125f,.25f,1,1); }
fragment float4 unpack(float4 p [[position]],texture2d<float> tex [[texture(5)]],
                       sampler point [[sampler(2)]]) {
    return float4(tex.sample(point,p.xy/256.f,level(0.f)).rgb,1);
}
