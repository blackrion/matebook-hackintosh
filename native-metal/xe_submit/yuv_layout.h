// SPDX-License-Identifier: MIT
#pragma once
static unsigned yuv_pitch(bool ten, unsigned plane) {
    return VIDEO_W * (ten ? 2 : 1) + 64 * (plane+1);
}

static unsigned chroma_offset(bool ten) { return ((VIDEO_H*yuv_pitch(ten,0)+4095)&~4095u)+4096; }
