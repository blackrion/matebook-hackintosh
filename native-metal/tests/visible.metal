// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;
struct ArgumentInfo { uint offset, input, output; };
struct Resource { texture2d<float> tex; sampler smp; };

[[visible]] float4 apply_gain(constant uchar *args, constant ArgumentInfo *info,
                              thread float4 *values, thread Resource *resources) {
    (void)resources;
    return values[info->input] * (float(args[info->offset]) / 255.0f);
}

[[visible]] float4 add_bias(constant uchar *args, constant ArgumentInfo *info,
                            thread float4 *values, thread Resource *resources) {
    (void)resources;
    return values[info->input] + float(args[info->offset]);
}
