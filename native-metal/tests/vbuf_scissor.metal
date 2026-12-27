// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct VertexIn {
    float2 pos [[attribute(0)]];
    float4 color [[attribute(1)]];
};
struct Raster {
    float4 position [[position]];
    float4 color;
};

vertex Raster vbuf_vs(VertexIn in [[stage_in]]) {
    return {float4(in.pos, 0.5f, 1), in.color};
}

fragment float4 vbuf_fs(Raster in [[stage_in]]) {
    return in.color;
}
