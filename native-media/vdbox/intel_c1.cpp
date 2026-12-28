// SPDX-License-Identifier: MIT
// Test-only Intel constructors/bitfields. Layout assumptions are NOT a VM.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define MEDIA_CLASS_DEFINE_END(name)
#define MOS_ZeroMemory(p,n) std::memset(p,0,n)
#include "mhw_vdbox_mfx_hwcmd_xe_lpm_plus.cpp"
#include "mhw_mi_hwcmd_xe_lpm_plus_base_next.h"
using M = mhw::vdbox::mfx::xe_lpm_plus_base::v0::Cmd;
using I = mhw::mi::xe_lpm_plus_base_next::Cmd;

template<class T> static void emit(const T &cmd) {
    static_assert(sizeof cmd == 4*T::dwSize);
    if (std::fwrite(&cmd, sizeof cmd, 1, stdout) != 1) std::exit(1);
}

int main() {
    static I::MFX_WAIT_CMD wait;
    static M::MFX_PIPE_MODE_SELECT_CMD mode;
    static M::MFX_SURFACE_STATE_CMD surface;
    static M::MFX_PIPE_BUF_ADDR_STATE_CMD pipe;
    static M::MFX_IND_OBJ_BASE_ADDR_STATE_CMD ind;
    static M::MFX_BSP_BUF_BASE_ADDR_STATE_CMD bsp;
    static M::MFD_AVC_PICID_STATE_CMD id;
    static M::MFX_AVC_IMG_STATE_CMD img;
    static M::MFX_QM_STATE_CMD qm;
    static M::MFX_AVC_DIRECTMODE_STATE_CMD mv;
    static M::MFX_AVC_SLICE_STATE_CMD slice;
    static M::MFD_AVC_BSD_OBJECT_CMD bsd;
    static I::MI_FLUSH_DW_CMD flush;
    static I::MI_BATCH_BUFFER_END_CMD end;
    wait.DW0.MfxSyncControlFlag = 1;
    mode.DW1.StandardSelect = M::MFX_PIPE_MODE_SELECT_CMD::STANDARD_SELECT_AVC;
    mode.DW1.PreDeblockingOutputEnablePredeblockoutenable = 1;
    mode.DW1.DecoderShortFormatMode = 1;
    surface.DW2.Width = surface.DW2.Height = 15;
    surface.DW3.Tilemode = 3;
    surface.DW3.SurfacePitch = 127;
    surface.DW3.InterleaveChroma = 1;
    surface.DW3.SurfaceFormat = 4;
    surface.DW4.YOffsetForUCb = surface.DW5.YOffsetForVCr = 32;
    pipe.DW1.PreDeblockingDestinationAddress = 0x9000 >> 6;
    pipe.DW2.PreDeblockingDestinationAddressHigh = 1;
    pipe.DW3.PreDeblockingMemoryObjectControlState = 7;
    pipe.DW13.IntraRowStoreScratchBufferBaseAddress = 0x2000 >> 6;
    pipe.DW14.Value = 1;
    pipe.DW15.IntraRowStoreScratchBufferMemoryObjectControlState = 18;
    pipe.DW16.DeblockingFilterRowStoreScratchBaseAddress = 0x3000 >> 6;
    pipe.DW17.Value = 1;
    pipe.DW18.DeblockingFilterRowStoreScratchMemoryObjectControlState = 6;
    for (auto &r : pipe.Refpicbaseaddr) r.DW0_1.BaseAddress = 0x100009000ull >> 6;
    pipe.DW51.ReferncePictureMemoryObjectControlState = 9;
    ind.MfxIndirectBitstreamObjectBaseAddress.DW0_1.BaseAddress = 0x100004;
    ind.MfxIndirectBitstreamObjectUpperBound.DW0_1.BaseAddress = 0x100005;
    ind.MfxIndirectBitstreamObjectAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9;
    bsp.DW1.BsdMpcRowStoreScratchBufferBaseAddressReadWrite = 0x5000 >> 6;
    bsp.DW2.Value = 1;
    bsp.DW3.BsdMpcRowStoreScratchBufferIndexToMemoryObjectControlStateMocsTables = 9;
    bsp.DW4.MprRowStoreScratchBufferBaseAddressReadWriteDecoderOnly = 0x6000 >> 6;
    bsp.DW5.Value = 1;
    bsp.DW6.MprRowStoreScratchBufferIndexToMemoryObjectControlStateMocsTables = 9;
    id.DW1.PictureidRemappingDisable = 1;
    img.DW1.FrameSize = 1;
    img.DW4.Framembonlyflag = img.DW4.Direct8X8Infflag = img.DW4.Chromaformatidc = 1;
    img.DW5.TrellisQuantizationChromaDisableTqchromadisable = 1;
    img.DW5.TrellisQuantizationRoundingTqr = 0;
    img.DW13.NumberOfActiveReferencePicturesFromL0 = img.DW13.NumberOfActiveReferencePicturesFromL1 = 1;
    img.DW14.DeblockingFilterControlPresentFlag = 1;
    emit(wait); emit(mode); emit(wait); emit(surface); emit(pipe); emit(ind); emit(bsp); emit(id); emit(img);
    for (unsigned kind = 0; kind < 4; ++kind) {
        qm.DW1.Obj2.Avc = kind;
        std::memset(qm.ForwardQuantizerMatrix, 16, kind < 2 ? 48 : 64);
        emit(qm);
    }
    for (auto &r : mv.DirectMvBufferBaseAddress) r.DW0_1.BaseAddress = 0x100008000ull >> 6;
    mv.DirectMvBufferForWriteBaseAddress.DW0_1.BaseAddress = 0x100007000ull >> 6;
    mv.DirectMvBufferAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9;
    mv.DirectMvBufferForWriteAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9;
    slice.DW1.SliceType = M::MFX_AVC_SLICE_STATE_CMD::SLICE_TYPE_ISLICE;
    slice.DW3.SliceQuantizationParameter = 26;
    slice.DW3.DisableDeblockingFilterIndicator = 1;
    slice.DW5.NextSliceVerticalPosition = 1;
    slice.DW6.IsLastSlice = 1;
    slice.DW9.Roundintra = 5;
    slice.DW9.Roundintraenable = 1;
    slice.DW9.Roundinter = 2;
    bsd.DW1.IndirectBsdDataLength = 390;
    bsd.DW2.IndirectBsdDataStartAddress = 21;
    bsd.DW3.IntraPredmode4X48X8LumaErrorControlBit = 1;
    bsd.DW4.FirstMacroblockMbBitOffset = 4;
    bsd.DW4.LastsliceFlag = bsd.DW4.FixPrevMbSkipped = 1;
    bsd.DW4.FirstMbByteOffsetOfSliceDataOrSliceHeader = 3;
    bsd.DW5.IntraPredictionErrorControlBitAppliedToIntra16X16Intra8X8Intra4X4LumaAndChroma = 1;
    bsd.DW5.Intra8X84X4PredictionErrorConcealmentControlBit = bsd.DW5.ISliceConcealmentMode = 1;
    flush.DW0.DwordLength = 2;
    emit(mv); emit(slice); emit(bsd); emit(flush); emit(end);
}
