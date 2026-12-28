// SPDX-License-Identifier: MIT
#pragma once
#include "vebox.h"

typedef enum { VE_BT709, VE_BT2020 } ve_matrix;
typedef struct {
    ve_format input, output;
    unsigned bytes_per_y, src_code, dst_code;
} ve_capability;
extern const ve_capability vecs_caps[2];

// Uncompressed Tile4 only. Byte extents include padding. Synthetic GPU VAs.
typedef struct {
    ve_format input, output;
    ve_matrix matrix;
    uint32_t width, height, src_pitch, dst_pitch;
    uint64_t src, dst, iecp, src_bytes, dst_bytes;
} ve_job;
enum { VE_COMMANDS = 21+9+9+27, VE_IECP = 133 };
typedef struct {
    uint32_t commands[VE_COMMANDS];
    uint32_t indirect[VE_IECP]; // separate page at job.iecp, never inline
} ve_packet;
bool vecs_pack(ve_packet *out, const ve_job *job);
bool vecs_verify(const ve_packet *packet, const ve_job *job);

// CPU-only decoder -> VECS/SFC handoff, not a hardware command buffer.
typedef enum { VE_AVC, VE_HEVC_MAIN10, VE_AV1_MAIN10 } ve_codec;
typedef struct {
    ve_job frame; // coded source dimensions, allocation sizes in bytes
    ve_codec codec;
    uint32_t decoded_uv_row; // decoder plane offset in source pitch units
    uint32_t x, y, width, height; // visible 4:2:0 crop
    uint32_t dst_width, dst_height, fps;
    uint64_t budget; // one decoded surface + RGB surface + IECP page
} ve_playback;
typedef struct {
    uint32_t x, y, uv_row, step_x_q16, step_y_q16;
    uint64_t y_base, uv_base, rgb_base;
    uint64_t allocation, bytes_per_second;
    uint32_t indirect[VE_IECP];
} ve_scale;
bool vecs_plan(ve_scale *out, const ve_playback *job);
