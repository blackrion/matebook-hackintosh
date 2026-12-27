// SPDX-License-Identifier: MIT
#include "tex_vertex.h"

__attribute__((noinline))
static float4 tap(texture2d<float> src, sampler nearest, float2 uv) {
    return src.sample(nearest, uv);
}

__attribute__((noinline))
static float4 blur(texture2d<float> src, sampler nearest, float2 uv) {
    const float2 dx = float2(1.0f / 128.0f, 0);
    return (tap(src, nearest, uv - dx) + tap(src, nearest, uv + dx)) * 0.25f
         + tap(src, nearest, uv) * 0.5f;
}

fragment float4 tex_fs(Vertex in [[stage_in]], texture2d<float> src [[texture(0)]],
                       sampler nearest [[sampler(0)]]) {
    return blur(src, nearest, in.uv) * in.tint;
}
