// SPDX-License-Identifier: MIT
// Test-only independent oracle. No runtime driver or GPU dependencies.
#include <stdint.h>
#include <string.h>
#define __gen_address_type uint64_t
#define __gen_user_data void
#define __gen_combine_address(d,l,a,b) ((a)+(b))
#include "gen125_pack.h"

#define PACK(name, ...) do { \
    struct GFX125_##name p = { GFX125_##name##_header }; \
    __VA_ARGS__ \
    uint32_t w[GFX125_##name##_length] = {0}; \
    GFX125_##name##_pack(NULL, w, &p); \
    if (fwrite(w, sizeof w, 1, stdout) != 1) return 1; \
} while (0)

int main(void) {
    // Mesa overrides the length but allocates all five words.
    PACK(MI_FLUSH_DW, p.DWordLength = 2; p.VideoPipelineCacheInvalidate = 1;);
    PACK(MI_FORCE_WAKEUP, p.MFXPowerWellControl = 1; p.MaskBits = 768;);
    PACK(MFX_WAIT, p.MFXSyncControlFlag = 1;);
    PACK(MFX_PIPE_MODE_SELECT,
         p.StandardSelect = SS_AVC; p.CodecSelect = Decode;
         p.DecoderShortFormatMode = ShortFormatDriverInterface;
         p.DecoderModeSelect = VLDMode; p.PostDeblockingOutputEnable = 1;);
    PACK(MFX_WAIT, p.MFXSyncControlFlag = 1;);
    PACK(MFX_SURFACE_STATE,
         p.Width = p.Height = 15; p.SurfacePitch = 63; p.TileWalk = TW_YMAJOR;
         p.InterleaveChroma = 1; p.SurfaceFormat = PLANAR_420_8;
         p.YOffsetforUCb = p.YOffsetforVCr = 16;);
    PACK(MFX_PIPE_BUF_ADDR_STATE,
         p.PreDeblockingDestinationAttributes.MOCS = 2;
         p.PostDeblockingDestinationAttributes.MOCS = 2;
         p.OriginalUncompressedPictureSourceAttributes.MOCS = 2;
         p.StreamOutDataDestinationAttributes.MOCS = 2;
         p.IntraRowStoreScratchBufferAttributes.MOCS = 2;
         p.DeblockingFilterRowStoreScratchAttributes.MOCS = 2;
         p.ReferencePictureAttributes.MOCS = 2;
         p.MBStatusBufferAttributes.MOCS = 2;
         p.MBILDBStreamOutBufferAttributes.MOCS = 2;
         p.SecondMBILDBStreamOutBufferAttributes.MOCS = 2;
         p.ScaledReferenceSurfaceAttributes.MOCS = 2;
         p.PostDeblockingDestinationAddress = 0x100001000;
         p.IntraRowStoreScratchBufferAddress = 0x100002000;
         p.DeblockingFilterRowStoreScratchAddress = 0x100003000;);
    PACK(MFX_IND_OBJ_BASE_ADDR_STATE,
         p.MFXIndirectBitstreamObjectAttributes.MOCS = 2;
         p.MFXIndirectMVObjectAttributes.MOCS = 2;
         p.MFDIndirectITCOEFFObjectAttributes.MOCS = 2;
         p.MFDIndirectITDBLKObjectAttributes.MOCS = 2;
         p.MFCIndirectPAKBSEObjectAttributes.MOCS = 2; p.MFXIndirectBitstreamObjectAddress = 0x100004000;);
    PACK(MFX_BSP_BUF_BASE_ADDR_STATE,
         p.BSDMPCRowStoreScratchBufferAttributes.MOCS = 2;
         p.MPRRowStoreScratchBufferAttributes.MOCS = 2;
         p.BitplaneReadBufferAttributes.MOCS = 2;
         p.BSDMPCRowStoreScratchBufferAddress = 0x100005000;
         p.MPRRowStoreScratchBufferAddress = 0x100006000;);
    PACK(MFD_AVC_DPB_STATE,);
    PACK(MFD_AVC_PICID_STATE, for (int i = 0; i < 16; i++) p.PictureID[i] = 0xffff;);
    PACK(MFX_AVC_IMG_STATE,
         p.FrameSize = 1; p.FrameMBOnly = 1; p.Direct8x8Inference = 1;
         p.ChromaFormatIDC = 1; p.TrellisQuantizationChromaDisable = 1;
         p.NumberofActiveReferencePicturesfromL0 = 1;
         p.NumberofActiveReferencePicturesfromL1 = 1;
         p.DeblockingFilterControlPresent = 1;);
    for (int i = 0; i < 2; i++) {
        PACK(MFX_QM_STATE, p.AVC = i;
             for (int q = 0; q < 48; q++) p.ForwardQuantizerMatrix[q] = 16;);
    }
    PACK(MFX_AVC_DIRECTMODE_STATE,
         p.DirectMVBufferAttributes.MOCS = 2;
         p.DirectMVBufferWriteAttributes.MOCS = 2; p.DirectMVBufferWriteAddress = 0x100007000;);
    PACK(MFD_AVC_BSD_OBJECT,
         p.IndirectBSDDataLength = 390; p.IndirectBSDDataStartAddress = 21;
         p.InlineData.LastSlice = p.InlineData.FixPrevMBSkipped = 1;
         p.InlineData.IntraPredictionErrorControl = 1;
         p.InlineData.Intra8x84x4PredictionErrorConcealmentControl = 1;
         p.InlineData.ISliceConcealmentMode = 1;);
    PACK(MI_FLUSH_DW,);
    PACK(MI_BATCH_BUFFER_END,);
    return 0;
}
