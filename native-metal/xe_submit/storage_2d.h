// SPDX-License-Identifier: MIT
#pragma once
#include "compute_batch.h"
#include "surface_submit.h"
#include "intel/dev/intel_device_info.h"

static bool bind_storage_2d(uint8_t *image) {
    struct intel_device_info info = {0};
    if (!intel_get_device_info_for_build(0x7d55,&info)) return false;
    info.mem_alignment = 4096;
    struct isl_device dev = {0};
    isl_device_init(&dev,&info);
    struct isl_surf surf;
    struct isl_surf_init_info init = {.dim=ISL_SURF_DIM_2D,.format=ISL_FORMAT_B8G8R8A8_UNORM,
        .width=SIDE,.height=SIDE,.depth=1,.levels=1,.array_len=1,.samples=1,
        .usage=ISL_SURF_USAGE_STORAGE_BIT,.row_pitch_B=SIDE*4,.tiling_flags=ISL_TILING_LINEAR_BIT};
    if (!isl_surf_init_s(&dev,&surf,&init) ||
        surf.size_B > RT_BYTES || surf.row_pitch_B != SIDE*4 || (BASE+RT)%surf.alignment_B) return false;
    struct isl_view view = {.usage=ISL_SURF_USAGE_STORAGE_BIT,.format=surf.format,
        .levels=1,.array_len=1,.swizzle=ISL_SWIZZLE_IDENTITY};
    isl_surf_fill_state(&dev,image+STATE+SURFACE,.surf=&surf,.view=&view,.address=BASE+RT,.mocs=2);
    uint32_t *table = (uint32_t *)(image+STATE+NM_CS_TABLE);
    table[1] = SURFACE;
    return true;
}
