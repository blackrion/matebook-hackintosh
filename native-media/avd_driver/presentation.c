// SPDX-License-Identifier: MIT
#include "presentation.h"

#define CAP(op, profile, level, src, dst, matrix, tile) \
    {{op, profile, level, src, dst, matrix, tile}, 4096, 2160}
static const xe_cap caps[] = {
    CAP(XE_DECODE, XE_AVC_HIGH,    52, 0, XE_NV12, 0, 0),
    CAP(XE_DECODE, XE_HEVC_MAIN,   51, 0, XE_NV12, 0, 0),
    CAP(XE_DECODE, XE_HEVC_MAIN10, 51, 0, XE_P010, 0, 0),
    CAP(XE_DECODE, XE_AV1_MAIN,    51, 0, XE_NV12, 0, 0),
    CAP(XE_DECODE, XE_AV1_MAIN,    51, 0, XE_P010, 0, 0),
    CAP(XE_ENCODE, XE_AVC_HIGH,     0, XE_NV12, 0, 0, 0),
    CAP(XE_ENCODE, XE_HEVC_MAIN,    0, XE_NV12, 0, 0, 0),
    CAP(XE_ENCODE, XE_HEVC_MAIN10,  0, XE_P010, 0, 0, 0),
    CAP(XE_VECS, 0, 0, XE_NV12, XE_BGRA8,   XE_BT709,  XE_TILE4),
    CAP(XE_VECS, 0, 0, XE_NV12, XE_BGRA8,   XE_BT2020, XE_TILE4),
    CAP(XE_VECS, 0, 0, XE_P010, XE_RGB10A2, XE_BT709,  XE_TILE4),
    CAP(XE_VECS, 0, 0, XE_P010, XE_RGB10A2, XE_BT2020, XE_TILE4),
};
#undef CAP

static const xe_cap *query(const xe_route *r, uint32_t w, uint32_t h) {
    if (!r || !w || !h || ((w | h) & 1)) return NULL;
    for (size_t i = 0; i < sizeof caps / sizeof caps[0]; ++i) {
        const xe_route *c = &caps[i].route;
        if (r->operation == c->operation && r->profile == c->profile &&
            r->level == c->level && r->input == c->input && r->output == c->output &&
            r->matrix == c->matrix && r->tiling == c->tiling &&
            w <= caps[i].max_width && h <= caps[i].max_height) return &caps[i];
    }
    return NULL;
}

static xe_result push(xe_reorder *q, xe_picture picture, bool idr) {
    if (!q || q->count > XE_DPB_LIMIT ||
        (q->started && picture.dts <= q->last_dts) ||
        (q->have_idr && picture.pts <= q->idr_pts) ||
        (q->emitted && picture.pts <= q->last_pts)) return XE_INVALID;
    // Descending PTS keeps the earliest frame at the tail. Validate before moving.
    unsigned i = 0;
    while (i < q->count && q->pending[i].pts > picture.pts) ++i;
    if (i < q->count && q->pending[i].pts == picture.pts) return XE_INVALID;
    if (idr && q->count && i != 0) return XE_INVALID;
    if (q->count == XE_DPB_LIMIT && i == q->count) return XE_INVALID;
    if ((idr && q->count) || q->count == XE_DPB_LIMIT) return XE_DRAIN;
    for (unsigned j = q->count; j > i; --j) q->pending[j] = q->pending[j-1];
    q->pending[i] = picture;
    ++q->count;
    if (idr) {
        q->have_idr = true;
        q->idr_pts = picture.pts;
    }
    q->started = true;
    q->last_dts = picture.dts;
    return XE_OK;
}

static xe_result pop(xe_reorder *q, xe_picture *out) {
    if (!q || !out || q->count > XE_DPB_LIMIT) return XE_INVALID;
    if (!q->count) return XE_EMPTY;
    *out = q->pending[--q->count];
    q->last_pts = out->pts;
    q->emitted = true;
    return XE_OK;
}

static void seek(xe_reorder *q) {
    if (q) *q = (xe_reorder){0};
}

static bool cadence(int64_t previous, int64_t next, unsigned fps) {
    return (fps == 24 || fps == 30 || fps == 60 || fps == 120) &&
           next > previous && (uint64_t)next - (uint64_t)previous == XE_TIMEBASE / fps;
}

const xe_presentation xe_avd_presentation = {
    caps, sizeof caps / sizeof caps[0], query, push, pop, seek, cadence
};
