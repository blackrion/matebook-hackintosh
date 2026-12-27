// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

vertex float4 mask_vs(uint id [[vertex_id]]) {
    uint scale = (id & 4u) ? 0x3f800000u : 0x3f000000u;
    return float4(as_type<float>(scale ^ (id << 31)),
                  as_type<float>(scale ^ ((id & 2u) << 30)), 0.5f, 1.0f);
}

fragment float4 mask_fs() {
    return float4(1,0,1,1);
}
