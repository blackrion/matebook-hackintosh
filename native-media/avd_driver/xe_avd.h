// SPDX-License-Identifier: MIT
#pragma once
#include "avd_abi_25g342.h"
#include <IOSurface/IOSurface.h>

// Private replay protocol. Only the prefixes in avd_abi_25g342.h are observed.
// The factory requires this opt-in so system clients cannot select live IO.
enum { XE_REPLAY = 0x58454156, XE_LIVE = 0x7d550001, XE_OFFLINE = 1,
       XE_RENDER = 0x3ea, XE_MFX = 0x3e9, XE_VEBOX = 0x3eb, XE_RAW = 0x72617762,
       XE_LIMIT = 32, XE_BYTES = 8192, XE_P010_BYTES = 12288, XE_P010 = 0x78343230,
       XE_AV1_LAYOUT = 0x41565031, XE_VEBOX_LAYOUT = 0x56454258,
       XE_HEVC_ENCODE = 0x48454e43, XE_QP = 1, XE_WORD_COUNT = 2, XE_FIRST_WORD = 3 };
typedef struct {
    uint32_t engines, ids[3], count;
    struct { uint32_t kind; uint64_t variant; } routes[0x24];
} xe_caps;
_Static_assert(offsetof(xe_caps, count) == 0x10, "capability count");
typedef struct { avd_pointer_list *descriptors; void **contexts; } xe_init;
typedef struct {
    uint32_t type, bytes, reserved, tag, planes, count;
    void **items;
} xe_raw;
_Static_assert(offsetof(xe_raw, tag) == 12 && offsetof(xe_raw, items) == 24, "rawb");
typedef struct { uint32_t type; IOSurfaceRef surface; } xe_texture;
typedef struct { void *context; uint32_t key, value; } xe_param;
typedef struct {
    uint32_t engine;
    uint32_t magic;
    uint32_t instance; // XE_MFX only: GT1 VCS0 or VCS1
    uint32_t signature;
    IOSurfaceRef surface;
} xe_transfer;
_Static_assert(offsetof(xe_transfer, surface) == 16, "HEVC surface");
typedef int32_t (*xe_delete)(void *);
typedef int32_t (*xe_list_op)(void *, avd_pointer_list *);
typedef int32_t (*xe_alloc)(void *, xe_raw *);
typedef int32_t (*xe_import)(void *, xe_texture *);
typedef int32_t (*xe_release)(void *, uint32_t);
typedef int32_t (*xe_parameter)(void *, xe_param *);
