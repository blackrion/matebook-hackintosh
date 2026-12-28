// SPDX-License-Identifier: MIT
#include "dpb.h"
#include <assert.h>
#include <limits.h>
#include <string.h>

int main(void) {
    dpb d = {0};
    dpb_lists r;
    assert(!dpb_insert(&d, DPB_P, 1, true, &r));
    assert(dpb_insert(&d, DPB_IDR, INT_MIN, true, &r));
    assert(!dpb_insert(&d, DPB_B, 2, true, &r));
    assert(dpb_insert(&d, DPB_P, 0, true, &r));
    assert(dpb_insert(&d, DPB_P, 4, true, &r));
    assert(dpb_insert(&d, DPB_P, INT_MAX, true, &r));
    dpb saved = d;
    assert(!dpb_insert(&d, DPB_P, 3, true, &r));
    assert(!dpb_insert(&d, DPB_B, 4, true, &r));
    assert(!dpb_insert(&d, DPB_IDR, 0, false, &r));
    assert(!dpb_release(&d, UINT_MAX) && !dpb_release(&d, 16));
    assert(!memcmp(&d, &saved, sizeof d));
    assert(dpb_insert(&d, DPB_B, 2, true, &r));
    assert(r.n0 == 4 && r.n1 == 4 && !memcmp(r.l0, (uint8_t[]){1,0,2,3}, 4)
           && !memcmp(r.l1, (uint8_t[]){2,3,1,0}, 4));
    for (int i = 0; i < 16; i++) {
        assert(dpb_insert(&d, i ? DPB_P : DPB_IDR, i, true, &r));
        assert(r.slot == i && r.n0 == i && !r.n1);
        for (int j = 0; j < i; j++) assert(r.l0[j] == i-1-j);
    }
    saved = d;
    assert(!dpb_insert(&d, DPB_P, 16, true, &r));
    assert(!memcmp(&saved,&d,sizeof d));
    // Explicitly retire the oldest reference only after the caller is done.
    assert(dpb_release(&d,0) && dpb_insert(&d,DPB_P,16,true,&r));
    assert(!r.slot && r.n0 == 15 && r.l0[0] == 15 && r.l0[14] == 1);
    d = saved;
    assert(dpb_release(&d, 15) && !dpb_release(&d, 15));
    assert(dpb_insert(&d, DPB_P, 16, true, &r) && r.slot == 15);
    assert(dpb_insert(&d, DPB_IDR, 0, true, &r) && d.used == 1 && !r.n0);
    assert(dpb_insert(&d, DPB_LOW_DELAY_B, 2, true, &r));
    assert(r.n0 == 1 && r.n1 == 1 && r.l0[0] == 0 && r.l1[0] == 0);
    saved = d;
    dpb_lists last = r;
    assert(!dpb_insert(&d, DPB_LOW_DELAY_B, 4, false, &r));
    assert(!memcmp(&d, &saved, sizeof d) && !memcmp(&r, &last, sizeof r));
    assert(dpb_insert(&d, DPB_LOW_DELAY_B, 4, true, &r));
    assert(r.n0 == 2 && r.n1 == 2 && r.l0[0] == 1 && r.l0[1] == 0 &&
           !memcmp(r.l0, r.l1, 2));
    assert(dpb_release(&d, 1) && dpb_release(&d, 2));
    assert(dpb_release(&d, 0) && !dpb_insert(&d, DPB_P, 1, true, &r));
}
