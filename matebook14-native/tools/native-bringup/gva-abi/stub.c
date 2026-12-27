// SPDX-License-Identifier: MIT
#include "avd_abi_25g342.h"

// Local diagnostic values only. Never publish a partially initialized table.
int32_t AVD_CreateAVDAccelerator(avd_table **out, const avd_input *input, avd_info *info)
{
    (void)input;
    (void)info;
    if (out) *out = NULL;
    return -0x47564101;
}

int32_t AVD_DestroyAVDAccelerator(avd_table *table)
{
    (void)table;
    return -0x47564102;
}
