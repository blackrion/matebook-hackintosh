// SPDX-License-Identifier: MIT
#pragma once
#include "compute_batch.h"
#include "edge_glass.h"

static bool texture_dispatch(uint8_t *image, const nm_air_module_t *cs, enum scene_kind kind) {
    bool indirect=kind==ARRAY_INDIRECT;
    bool cube=kind==CUBE, volume=kind==VOLUME;
    struct intel_device_info info={0};
    if (!intel_get_device_info_for_build(0x7d55,&info)) return false;
    info.mem_alignment=4096;
    struct isl_device dev={0};
    isl_device_init(&dev,&info);
    if (volume || cube) {
        if (!volume_surface(&dev,image+STATE,cube,true)) return false;
    } else if (!array_surface(&dev,image+STATE+SURFACE,true)) return false;
    *(uint32_t *)(image+STATE+NM_CS_TABLE+4)=SURFACE;
    nm_intel_cs_binary_t bin={0};
    char err[256]={0};
    bool ok=cs->arg_count==2 && cs->args[0].kind==NM_ARG_TEXTURE && cs->args[0].writable &&
        !cs->args[0].buffer_index && cs->args[1].kind==NM_ARG_THREAD_POSITION_IN_GRID &&
        nm_compile_air_to_intel_cs(cs,32,&bin,err,sizeof(err)) && bin.validated && !bin.num_buffers &&
        !bin.scratch_bytes && !bin.push_size && !bin.shared_bytes && bin.binary_size<=4096 &&
        bin.prog_offset<bin.binary_size && bin.local_size[0]==32;
    if (ok) {
        memcpy(image+VS_OFFSET,bin.binary,bin.binary_size);
        const uint32_t grid[]={TEX_SIDE/32,TEX_SIDE,volume ? 8u : cube ? 6u : 4u};
        if (indirect) memcpy(image+SYNC+64,grid,sizeof(grid));
        size_t n=emit_compute_grid((uint32_t *)image,&bin,BASE+VS_OFFSET,0,0,0,
            BASE+SYNC+8,grid[0],grid[1],BASE+STATE,grid[2],indirect ? BASE+SYNC+64 : 0);
        printf("CCS0 grid=%ux%ux%u SIMD%u ISA=%u batch=%zu indirect=%d\n",
               grid[0],grid[1],grid[2],bin.simd_size,bin.binary_size,n,indirect);
        ok=n && n<=VS_OFFSET;
    }
    if (!ok) fprintf(stderr,"%s %s\n",cs->kernel_name,err);
    nm_intel_cs_binary_dispose(&bin);
    return ok;
}
