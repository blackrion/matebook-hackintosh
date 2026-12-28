// SPDX-License-Identifier: MIT
// Exercise the generated video packer. No relocations or real GPU addresses.
#include <stdint.h>
#define __gen_address_type uint64_t
#define __gen_user_data void
#define __gen_combine_address(data, location, address, delta) ((address) + (delta))
#include "pack.h"

int main(void) {
    struct GFX125_MFX_PIPE_BUF_ADDR_STATE pipe = { GFX125_MFX_PIPE_BUF_ADDR_STATE_header };
    uint32_t dw[GFX125_MFX_PIPE_BUF_ADDR_STATE_length];
    _Static_assert(GFX125_MFX_PIPE_BUF_ADDR_STATE_length == 65, "check Mesa PIPE length");
    // MOCS is nonzero in XML. Keep every unrelated attribute constant.
    pipe.PreDeblockingDestinationAttributes.MOCS = 2;
    pipe.PostDeblockingDestinationAttributes.MOCS = 2;
    pipe.OriginalUncompressedPictureSourceAttributes.MOCS = 2;
    pipe.StreamOutDataDestinationAttributes.MOCS = 2;
    pipe.IntraRowStoreScratchBufferAttributes.MOCS = 2;
    pipe.DeblockingFilterRowStoreScratchAttributes.MOCS = 2;
    pipe.MBStatusBufferAttributes.MOCS = 2;
    pipe.MBILDBStreamOutBufferAttributes.MOCS = 2;
    pipe.SecondMBILDBStreamOutBufferAttributes.MOCS = 2;
    pipe.ScaledReferenceSurfaceAttributes.MOCS = 2;
    for (unsigned i = 1; i < 128; ++i) {
        pipe.ReferencePictureAttributes.MOCS = i;
        GFX125_MFX_PIPE_BUF_ADDR_STATE_pack(NULL, dw, &pipe);
        if (dw[0] != 0x7002003f || dw[51] != i) return 1;
        if (printf("%08x\n", dw[51]) < 0) return 1;
    }
    return fflush(stdout) != 0;
}
