// SPDX-License-Identifier: MIT
#define EMIT(cmd, ...) do { struct GFX125_##cmd packet = { GFX125_##cmd##_header, __VA_ARGS__ }; \
    GFX125_##cmd##_pack(NULL,dw,&packet); dw += GFX125_##cmd##_length; } while (0)
static size_t encodeCopy(uint8_t *mem, unsigned rows, bool src, bool dst) {
    uint32_t *dw = (uint32_t *)mem;
    // Gen12.5 MTL UC MOCS index 9 starts one bit above the packer's field.
    EMIT(XY_BLOCK_COPY_BLT, .ColorDepth=XY_BPP_32_BIT,.DestinationX2=SIDE,.DestinationY2=rows,
         .SourceBaseAddress=address(0,false,RT),.DestinationBaseAddress=address(1,false,RT),
         .SourceTargetMemory=XY_MEM_SYSTEM,.DestinationTargetMemory=XY_MEM_SYSTEM,
         .SourceMOCS=9<<1,.DestinationMOCS=9<<1,
         .SourcePitch=(src ? SIDE : SIDE*4)-1,.DestinationPitch=(dst ? SIDE : SIDE*4)-1,
         .SourceTiling=src ? XY_TILE_4 : XY_TILE_LINEAR,.DestinationTiling=dst ? XY_TILE_4 : XY_TILE_LINEAR,
         .SourceSurfaceType=XY_SURFTYPE_2D,.DestinationSurfaceType=XY_SURFTYPE_2D,
         .SourceSurfaceWidth=SIDE-1,.SourceSurfaceHeight=rows-1,
         .DestinationSurfaceWidth=SIDE-1,.DestinationSurfaceHeight=rows-1,
         .SourceHorizontalAlign=HALIGN_128,.DestinationHorizontalAlign=HALIGN_128,
         .SourceVerticalAlign=VALIGN_4,.DestinationVerticalAlign=VALIGN_4);
    EMIT(MI_FLUSH_DW,.PostSyncOperation=WriteImmediateData,.DestinationAddressType=DAT_PPGTT,
         .Address=BASE+SYNC+8,.ImmediateData=POST);
    EMIT(MI_BATCH_BUFFER_END);
#undef EMIT
    return (uint8_t *)dw-mem;
}
