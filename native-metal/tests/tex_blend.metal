// SPDX-License-Identifier: MIT
#include "tex_vertex.h"

fragment float4 tex_fs(Vertex in [[stage_in]], texture2d<float> src [[texture(0)]],
                       sampler nearest [[sampler(0)]]) {
    return src.sample(nearest, in.uv) * in.tint;
}
