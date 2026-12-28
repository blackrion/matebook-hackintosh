// SPDX-License-Identifier: MIT
#ifndef XE_AVD_PRESENTATION_H
#define XE_AVD_PRESENTATION_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Local declarations only. None of these identifiers are Apple selectors.
enum { XE_DECODE = 1, XE_ENCODE, XE_VECS };
enum { XE_AVC_HIGH = 1, XE_HEVC_MAIN, XE_HEVC_MAIN10, XE_AV1_MAIN };
enum { XE_NV12 = 1, XE_P010, XE_BGRA8, XE_RGB10A2 };
enum { XE_BT709 = 1, XE_BT2020 };
enum { XE_TILE4 = 1 };
typedef struct {
    uint32_t operation, profile, level, input, output, matrix, tiling;
} xe_route; // level in tenths. Zero denotes an inapplicable or unspecified field.
typedef struct {
    xe_route route;
    uint32_t max_width, max_height;
} xe_cap;

enum { XE_DPB_LIMIT = 16, XE_TIMEBASE = 120000 };
typedef struct {
    int64_t pts, dts;
    uint64_t token;
} xe_picture;

// Single owner per stream. Zero initialize before first push.
typedef struct {
    xe_picture pending[XE_DPB_LIMIT];
    unsigned count;
    bool started, emitted, have_idr;
    int64_t last_dts, last_pts, idr_pts;
} xe_reorder;

typedef enum { XE_OK, XE_INVALID, XE_DRAIN, XE_EMPTY } xe_result;

// XeVADriver ordinary table.private_data, valid until destroy. No service access.
typedef struct {
    const xe_cap *caps;
    size_t count;
    const xe_cap *(*query)(const xe_route *, uint32_t width, uint32_t height);
    // On XE_DRAIN pop the previous pictures and retry the same input.
    xe_result (*push)(xe_reorder *, xe_picture, bool idr);
    xe_result (*pop)(xe_reorder *, xe_picture *);
    void (*seek)(xe_reorder *);
    bool (*cadence)(int64_t previous, int64_t next, unsigned fps);
} xe_presentation;

extern const xe_presentation xe_avd_presentation;
#endif
