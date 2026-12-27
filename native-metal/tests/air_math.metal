// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

// Offline coverage independent of the installed SkyLight release.
struct Params {
    float4x4 matrix;
    float4 bias;
};

fragment float4 air_math(float4 p [[position]], const device Params &u [[buffer(0)]]) {
    half4 h = half4(fma(u.matrix[2], p, u.bias));
    return clamp(fabs(float4(h)), u.matrix[0], u.matrix[1]);
}
