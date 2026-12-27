// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Raster {
    float4 position [[position]];
    float2 tags;
};

vertex Raster primitives_vs(uint v [[vertex_id]], uint instance [[instance_id]]) {
    // Two columns. IDs 0..3 cover the middle rows, 4..7 cover the full height.
    float farPlane = float(v >> 2);
    float x = float(v & 1) + float(instance) - 1.0f;
    float y = (float(v & 2) - 1.0f) * (0.5f + 0.5f * farPlane);
    return {float4(x, y, 0.25f + 0.5f * farPlane, 1), float2(instance, farPlane)};
}

struct Targets {
    float4 first [[color(0)]];
    float4 second [[color(1)]];
};

fragment Targets primitives_fs(Raster in [[stage_in]]) {
    return {float4(in.tags, 0, 1), float4(1, 1 - in.tags.y, 1 - in.tags.x, 1)};
}
