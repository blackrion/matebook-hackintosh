// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { DPB_SLOTS = 16 };
typedef enum { DPB_IDR, DPB_P, DPB_B, DPB_LOW_DELAY_B } dpb_kind;
typedef struct {
    uint16_t used;
    int32_t poc[DPB_SLOTS];
} dpb;
typedef struct {
    uint8_t slot, n0, n1;
    uint8_t l0[DPB_SLOTS], l1[DPB_SLOTS];
} dpb_lists;

// Short-term progressive references. Caller supplies unwrapped POC and
// retires unused slots explicitly. Failed transitions preserve both outputs.
bool dpb_insert(dpb *, dpb_kind, int32_t poc, bool intact, dpb_lists *);
bool dpb_release(dpb *, unsigned slot);
