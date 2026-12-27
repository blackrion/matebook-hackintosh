// SPDX-License-Identifier: MIT
#include "dpb.h"

bool dpb_release(dpb *d, unsigned slot) {
    if (!d || slot >= DPB_SLOTS || !(d->used & (1u << slot))) return false;
    d->used &= ~(1u << slot);
    d->poc[slot] = 0;
    return true;
}

bool dpb_insert(dpb *d, dpb_kind kind, int32_t poc, bool intact, dpb_lists *out) {
    if (!d || !out || !intact || (unsigned)kind > DPB_LOW_DELAY_B) return false;
    dpb next = kind == DPB_IDR ? (dpb){0} : *d;
    dpb_lists refs = {.slot=DPB_SLOTS};
    for (unsigned i = 0; i < DPB_SLOTS; i++) {
        if (!(next.used & (1u << i))) {
            if (refs.slot == DPB_SLOTS) refs.slot = i;
            continue;
        }
        int32_t p = next.poc[i];
        if (p == poc || (kind != DPB_B && p > poc)) return false;
        bool past = p < poc;
        uint8_t *list = past ? refs.l0 : refs.l1;
        unsigned j = past ? refs.n0++ : refs.n1++;
        while (j && (past ? next.poc[list[j-1]] < p : next.poc[list[j-1]] > p)) {
            list[j] = list[j-1];
            j--;
        }
        list[j] = i;
    }
    if (refs.slot == DPB_SLOTS || (kind != DPB_IDR && !refs.n0) ||
        (kind == DPB_B && !refs.n1)) return false;
    // B defaults start with the nearest picture on the requested side.
    if (kind == DPB_B) {
        unsigned past = refs.n0, future = refs.n1;
        for (unsigned i = 0; i < future; i++) refs.l0[refs.n0++] = refs.l1[i];
        for (unsigned i = 0; i < past; i++) refs.l1[refs.n1++] = refs.l0[i];
    }
    if (kind == DPB_LOW_DELAY_B) {
        for (unsigned i = 0; i < refs.n0; i++) refs.l1[refs.n1++] = refs.l0[i];
    }
    next.used |= 1u << refs.slot;
    next.poc[refs.slot] = poc;
    *d = next;
    *out = refs;
    return true;
}
