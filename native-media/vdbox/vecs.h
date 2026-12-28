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
