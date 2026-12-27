// SPDX-License-Identifier: MIT
#pragma once
#include "xe_live.h"

// Mesa f01e9b0 common/mi_builder.h mi_adjust_reg_num and MI_VALUE_TYPE_MEM32.
// Each command streamer adds its own base. Never hard-code a CCS MMIO base.
static inline void load_cs_register(uint32_t **dw, unsigned reg, uint64_t address) {
    GFX125_MI_LOAD_REGISTER_MEM_pack(NULL,*dw,&(struct GFX125_MI_LOAD_REGISTER_MEM){
        GFX125_MI_LOAD_REGISTER_MEM_header,
        .AddCSMMIOStartOffset=true,.RegisterAddress=reg-0x2000,.MemoryAddress=address});
    *dw += GFX125_MI_LOAD_REGISTER_MEM_length;
}
