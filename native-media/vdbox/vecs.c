// SPDX-License-Identifier: MIT
// Xe_LPM_plus VEBOX offline field model. No engine submission or MMIO.
#include "vecs.h"

const ve_capability vecs_caps[2] = {
    {VE_NV12, VE_BGRA8, 1, 4, 17},
    {VE_P010, VE_RGB10A2, 2, 12, 7},
};

static bool range(uint64_t base, uint64_t bytes, uint64_t need) {
    const uint64_t limit = 1ull << 48;
    return base && !(base & 4095) && base < limit && bytes >= need && bytes <= limit-base;
}

static bool separate(uint64_t a, uint64_t n, uint64_t b, uint64_t m) {
    return a+n <= b || b+m <= a;
}

static uint32_t rows(uint32_t h) {
    return (h+31u) & ~31u;
}

static const ve_capability *validate(const ve_job *j, uint32_t dw, uint32_t dh) {
    if (!j || (unsigned)j->input > VE_P010 || (unsigned)j->matrix > VE_BT2020 ||
        !j->width || !j->height || ((j->width | j->height) & 1) ||
        j->width > 16384 || j->height > 16384) return NULL;
    const ve_capability *cap = &vecs_caps[j->input];
    if (j->output != cap->output || j->src_pitch < j->width*cap->bytes_per_y ||
        j->dst_pitch < dw*4 || ((j->src_pitch | j->dst_pitch) & 127) ||
        j->src_pitch > 131072 || j->dst_pitch > 131072) return NULL;
    uint64_t yuv = (uint64_t)j->src_pitch * (rows(j->height)+rows(j->height/2));
    uint64_t rgb = (uint64_t)j->dst_pitch * rows(dh);
    if (!range(j->src,j->src_bytes,yuv) || !range(j->dst,j->dst_bytes,rgb) ||
        !range(j->iecp,4096,4096) || !separate(j->src,j->src_bytes,j->dst,j->dst_bytes) ||
        !separate(j->src,j->src_bytes,j->iecp,4096) ||
        !separate(j->dst,j->dst_bytes,j->iecp,4096)) return NULL;
    return cap;
}

static void address(uint32_t *p, uint64_t va) {
    p[0] = (uint32_t)va;
    p[1] = (uint32_t)(va >> 32);
}

static void csc(uint32_t *indirect, ve_matrix standard) {
    // Limited YCbCr -> full RGB, signed 19-bit Q16. 2020 matches Intel
    // Xe_LPM_plus_base non-LUT path. Offsets are in 15-bit sample units.
    static const int32_t matrix[2][9] = {
        {76309,0,117489,76309,-13975,-34925,76309,138438,0},
        {76607,0,110443,76607,-12325,-42793,76607,140911,0}
    };
    uint32_t *c = indirect+73;
    for (unsigned k = 0; k < 9; ++k) c[k] = (uint32_t)matrix[standard][k] & 0x7ffff;
    c[0] |= 1u<<31;
    c[9] = (uint16_t)-2048;
    c[10] = c[11] = (uint16_t)-16384;
}

bool vecs_pack(ve_packet *out, const ve_job *j) {
    const ve_capability *cap = j ? validate(j,j->width,j->height) : NULL;
    if (!out || !cap) return false;
    *out = (ve_packet){0};
    uint32_t *p = out->commands;
    p[0] = 0x74020013;
    p[1] = (1u<<19) | (1u<<2); // single pipe, global IECP
    address(p+4,j->iecp);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t *s = p+21+9*i;
        unsigned pitch = i ? j->dst_pitch : j->src_pitch;
        s[0] = 0x74000007;
        s[1] = i;
        s[2] = ((j->width-1)<<4) | ((j->height-1)<<18);
        s[3] = ((i ? cap->dst_code : cap->src_code)<<27) |
               ((!i ? 1u : 0u)<<20) | ((pitch-1)<<3) | 3u;
        s[4] = i ? 0 : rows(j->height);
        s[7] = pitch-1;
    }
    uint32_t *di = p+39;
    di[0] = 0x74030019;
    di[1] = di[24] = j->width-1;
    di[26] = j->height-1;
    address(di+2,j->src);
    address(di+12,j->dst);
    csc(out->indirect,j->matrix);
    return true;
}

bool vecs_verify(const ve_packet *packet, const ve_job *job) {
    ve_packet expected;
    if (!packet || !vecs_pack(&expected,job)) return false;
    for (unsigned i = 0; i < VE_COMMANDS; ++i)
        if (packet->commands[i] != expected.commands[i]) return false;
    for (unsigned i = 0; i < VE_IECP; ++i)
        if (packet->indirect[i] != expected.indirect[i]) return false;
    return true;
}

bool vecs_plan(ve_scale *out, const ve_playback *job) {
    if (!out || !job || (unsigned)job->codec > VE_AV1_MAIN10 ||
        !job->fps || job->fps > 60) return false;
    const ve_job *j = &job->frame;
    uint32_t dw = job->dst_width, dh = job->dst_height;
    if (!dw || !dh || dw > 16384 || dh > 16384 ||
        !validate(j,dw,dh) || j->input != (job->codec == VE_AVC ? VE_NV12 : VE_P010) ||
        job->decoded_uv_row != rows(j->height) ||
        ((j->src_bytes | j->dst_bytes) & 4095)) return false;
    // Subtract only after bounding the origin. A visible region need not
    // begin at a tile boundary. Keep the allocation base and UV offset fixed.
    if (!job->width || !job->height || ((job->x|job->y|job->width|job->height)&1) ||
        job->x >= j->width || job->y >= j->height ||
        job->width > j->width-job->x || job->height > j->height-job->y) return false;
    // Both extents are bounded by the 48-bit address space above.
    uint64_t size = j->src_bytes + j->dst_bytes + 4096;
    if (size > job->budget) return false;
    *out = (ve_scale){
        .x = job->x, .y = job->y, .uv_row = rows(j->height),
        .y_base = j->src, .uv_base = j->src+(uint64_t)job->decoded_uv_row*j->src_pitch,
        .rgb_base = j->dst,
        .step_x_q16 = (job->width<<16)/dw,
        .step_y_q16 = (job->height<<16)/dh,
        .allocation = size,
        .bytes_per_second = (size-4096)*job->fps
    };
    csc(out->indirect,j->matrix);
    return true;
}
