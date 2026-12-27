// SPDX-License-Identifier: MIT
#include "surface_submit.h"

static uint32_t background(bool tiled) { (void)tiled; return SENTINEL; }
static uint32_t source(unsigned x, unsigned y) {
    return 0xff000000u | ((x^y)<<16) | (y<<8) | x;
}

static bool verify(const uint32_t *pixels, bool surface, bool tiled) {
    unsigned exact = 0;
    for (unsigned y=0; y<SIDE; y++) for (unsigned x=0; x<SIDE; x++)
        exact += pixels[tiled ? tile4_index(x,y) : y*SIDE+x] == source(x,y);
    printf("BCS0 %s exact=%u/65536\n",tiled ? "Linear -> Tile4" : "Tile4 -> Linear",exact);
    return surface && exact == SIDE*SIDE;
}

static bool build(uint32_t *dw) {
    // gen125 exposes BLOCK_COPY, not FAST_COPY. MTL UC index 9 is
    // encoded at bit 22, while the generated MOCS field begins at bit 21.
    const unsigned mocs = 9 << 1;
    for (unsigned pass=0; pass<2; pass++) {
        struct GFX125_XY_BLOCK_COPY_BLT blit = {
            GFX125_XY_BLOCK_COPY_BLT_header,
            .ColorDepth=XY_BPP_32_BIT,.DestinationX2=SIDE,.DestinationY2=SIDE,
            .SourceBaseAddress=BASE+RT+pass*RT_BYTES,
            .DestinationBaseAddress=BASE+RT+(pass+1)*RT_BYTES,
            .SourceTargetMemory=XY_MEM_SYSTEM,.DestinationTargetMemory=XY_MEM_SYSTEM,
            .SourceMOCS=mocs,.DestinationMOCS=mocs,
            .SourcePitch=(pass ? SIDE : SIDE*4)-1,.DestinationPitch=(pass ? SIDE*4 : SIDE)-1,
            .SourceTiling=pass ? XY_TILE_4 : XY_TILE_LINEAR,
            .DestinationTiling=pass ? XY_TILE_LINEAR : XY_TILE_4,
            .SourceSurfaceType=XY_SURFTYPE_2D,.DestinationSurfaceType=XY_SURFTYPE_2D,
            .SourceSurfaceWidth=SIDE-1,.SourceSurfaceHeight=SIDE-1,
            .DestinationSurfaceWidth=SIDE-1,.DestinationSurfaceHeight=SIDE-1,
            .SourceHorizontalAlign=HALIGN_128,.DestinationHorizontalAlign=HALIGN_128,
            .SourceVerticalAlign=VALIGN_4,.DestinationVerticalAlign=VALIGN_4,
        };
        GFX125_XY_BLOCK_COPY_BLT_pack(NULL,dw,&blit);
        if (dw[0]!=0x50500014 || dw[pass ? 8 : 1]!=0x824000ff ||
            dw[pass ? 1 : 8]!=0x024003ff || dw[6]!=0x80000000 || dw[11]!=0x80000000 ||
            dw[18]!=11 || dw[21]!=11) return false;
        dw += GFX125_XY_BLOCK_COPY_BLT_length;
        GFX125_MI_FLUSH_DW_pack(NULL,dw,&(struct GFX125_MI_FLUSH_DW){
            GFX125_MI_FLUSH_DW_header,.PostSyncOperation=WriteImmediateData,
            .DestinationAddressType=DAT_PPGTT,.Address=BASE+SYNC+(pass ? 8 : 16),
            .ImmediateData=pass ? POST : 1});
        dw += GFX125_MI_FLUSH_DW_length;
    }
    GFX125_MI_BATCH_BUFFER_END_pack(NULL,dw,&(struct GFX125_MI_BATCH_BUFFER_END){
        GFX125_MI_BATCH_BUFFER_END_header});
    return true;
}

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    const scene test = {.background=background,.verify=verify,.copy_source=source};
    uint8_t *image = calloc(1,RT);
    if (!image) return 1;
    int rc = !build((uint32_t *)image) || !audit_passed(audit_loaded_images()) ||
             (!offline && submit(image,true,false,&test,false));
    free(image);
    return rc;
}
