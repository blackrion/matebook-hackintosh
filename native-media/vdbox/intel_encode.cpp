// SPDX-License-Identifier: MIT
// Test only. Intel 8d86c52 constructors, fields and independent RBSP vectors
// from frame.c and hevc_frame.py (Annex B emulation prevention removed).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define MEDIA_CLASS_DEFINE_END(name)
#define MOS_ZeroMemory(p,n) std::memset(p,0,n)
#include "mhw_vdbox_mfx_hwcmd_xe_lpm_plus.cpp"
#include "mhw_vdbox_hcp_hwcmd_xe_lpm_plus.h"
using M = mhw::vdbox::mfx::xe_lpm_plus_base::v0::Cmd;
using H = mhw::vdbox::hcp::xe_lpm_plus_base::v0::Cmd;

template<class T> static void emit(const T &cmd) {
    static_assert(sizeof cmd == 4*T::dwSize);
    if (std::fwrite(&cmd, sizeof cmd, 1, stdout) != 1) std::exit(1);
}

template<class T> static void insert(const char *hex, unsigned skip, bool last, unsigned unused = 0) {
    T cmd;
    unsigned char raw[64] = {};
    unsigned bytes = std::strlen(hex)/2;
    for (unsigned i = 0; i < bytes; i++)
        if (std::sscanf(hex+2*i, "%2hhx", raw+i) != 1) std::exit(1);
    cmd.DW0.DwordLength = (bytes+3)/4;
    cmd.DW1.LastheaderflagLastsrcheaderdatainsertcommandflag = last;
    cmd.DW1.SliceHeaderIndicator = last;
    cmd.DW1.EmulationflagEmulationbytebitsinsertenable = 1;
    cmd.DW1.SkipemulbytecntSkipEmulationByteCount = skip;
    cmd.DW1.DatabitsinlastdwSrcdataendingbitinclusion50 = (bytes*8-unused-1)%32+1;
    emit(cmd);
    if (std::fwrite(raw, 4, cmd.DW0.DwordLength, stdout) != cmd.DW0.DwordLength) std::exit(1);
}

// Synthetic page numbers for test_encode_session.c, L0 is always slot zero.
static void avc_buffers(bool predicted) {
    static M::MFX_SURFACE_STATE_CMD surface;
    static M::MFX_PIPE_BUF_ADDR_STATE_CMD pipe;
    static M::MFX_IND_OBJ_BASE_ADDR_STATE_CMD indirect;
    surface.DW2.Width = surface.DW2.Height = 15;
    surface.DW3.Tilemode = 3;
    surface.DW3.SurfacePitch = 127;
    surface.DW3.InterleaveChroma = 1;
    surface.DW3.SurfaceFormat = 4;
    surface.DW4.YOffsetForUCb = surface.DW5.YOffsetForVCr = 32;
    surface.DW1.SurfaceId = 0;
    emit(surface);
    surface.DW1.SurfaceId = 4;
    emit(surface);
    pipe.DW1.PreDeblockingDestinationAddress = (predicted ? 9 : 5)*64;
    pipe.DW2.PreDeblockingDestinationAddressHigh = 1;
    pipe.DW7.OriginalUncompressedPictureSourceAddress = 64;
    pipe.DW8.OriginalUncompressedPictureSourceAddressHigh = 1;
    if (predicted) pipe.Refpicbaseaddr[0].DW0_1.BaseAddress = 0x100005*64;
    indirect.MfcIndirectPakBseObjectBaseAddress.DW0_1.BaseAddress = 0x10000d;
    indirect.MfcIndirectPakBseObjectUpperBound.DW0_1.BaseAddress = 0x10001d;
    emit(pipe); emit(indirect);
}

static void hevc_buffers(bool predicted, bool ten) {
    static H::HCP_SURFACE_STATE_CMD surface;
    static H::HCP_PIPE_BUF_ADDR_STATE_CMD pipe;
    static H::HCP_IND_OBJ_BASE_ADDR_STATE_CMD indirect;
    surface.DW1.SurfacePitchMinus1 = 127;
    using S = H::HCP_SURFACE_STATE_CMD;
    surface.DW2.SurfaceFormat = ten ? S::SURFACE_FORMAT_P010VARIANT : S::SURFACE_FORMAT_PLANAR4208;
    surface.DW2.YOffsetForUCbInPixel = 64;
    surface.DW3.YOffsetForVCr = 64;
    surface.DW1.SurfaceId = 0;
    emit(surface);
    if (ten) surface.DW2.SurfaceFormat = S::SURFACE_FORMAT_P010;
    surface.DW1.SurfaceId = 1;
    emit(surface);
    if (predicted) {
        if (ten) surface.DW2.SurfaceFormat = S::SURFACE_FORMAT_P010VARIANT;
        surface.DW1.SurfaceId = 5;
        emit(surface);
    }
    pipe.DecodedPicture.DW0_1.BaseAddress = predicted ? 0x100009 : 0x100005;
    pipe.DecodedPictureMemoryAddressAttributes.DW0.TileMode = 3;
    pipe.OriginalUncompressedPictureSource.DW0_1.BaseAddress = 0x100001*64;
    pipe.OriginalUncompressedPictureSourceMemoryAddressAttributes.DW0.TileMode = 3;
    pipe.ReferencePictureBaseAddressRefaddr07[0].DW0_1.BaseAddress = predicted ? 0x100005*64 : 0;
    pipe.ReferencePictureBaseAddressMemoryAddressAttributes.DW0.TileMode = predicted ? 3 : 0;
    indirect.DW9_10.HcpPakBseObjectBaseAddress = 0x10000d000ull;
    indirect.HcpPakBseObjectAccessUpperBound.DW0_1.BaseAddress = 0x10001d;
    emit(pipe); emit(indirect);
}

int main(int argc, char **) {
    bool session = argc == 2;
    static M::MFX_PIPE_MODE_SELECT_CMD mode;
    static M::MFX_AVC_IMG_STATE_CMD img;
    static M::MFX_FQM_STATE_CMD fqm;
    static M::MFX_AVC_SLICE_STATE_CMD slice;
    mode.DW1.StandardSelect = M::MFX_PIPE_MODE_SELECT_CMD::STANDARD_SELECT_AVC;
    mode.DW1.CodecSelect = M::MFX_PIPE_MODE_SELECT_CMD::CODEC_SELECT_ENCODE;
    img.DW1.FrameSize = 1;
    img.DW2.FrameWidth = img.DW2.FrameHeight = 0;
    img.DW4.Framembonlyflag = img.DW4.Direct8X8Infflag = img.DW4.Chromaformatidc = 1;
    img.DW13.InitialQpValue = 26;
    img.DW14.DeblockingFilterControlPresentFlag = 1;
    fqm.DW1.Obj2.Avc = 0;
    for (int i=0; i<24; i++) fqm.ForwardQuantizerMatrix[i] = 4096*65537;
    slice.DW1.SliceType = M::MFX_AVC_SLICE_STATE_CMD::SLICE_TYPE_ISLICE;
    slice.DW3.SliceQuantizationParameter = 26;
    slice.DW3.DisableDeblockingFilterIndicator = 1;
    slice.DW5.NextSliceVerticalPosition = 1;
    slice.DW6.IsLastSlice = slice.DW6.Emulationbytesliceinsertenable = 1;
    slice.DW6.HeaderInsertionPresentInBitstream = slice.DW6.SlicedataInsertionPresentInBitstream = 1;
    slice.DW6.TailInsertionPresentInBitstream = 1;
    mode.DW1.PreDeblockingOutputEnablePredeblockoutenable = session;
    emit(mode);
    if (session) avc_buffers(false);
    emit(img); emit(fqm); emit(slice);
    using A = M::MFX_PAK_INSERT_OBJECT_CMD;
    insert<A>("000000016742c00af4f2", 5, false);
    insert<A>("0000000168ce3c80", 5, false);
    insert<A>("00000165b840a0", 4, true, 4);

    if (session) {
        static M::MFX_AVC_REF_IDX_STATE_CMD refs;
        img.DW13.NumberOfActiveReferencePicturesFromL0 = 1;
        img.DW15.CurrPicFrameNum = 1;
        fqm.DW1.Obj2.Avc = 1;
        slice.DW1.SliceType = M::MFX_AVC_SLICE_STATE_CMD::SLICE_TYPE_PSLICE;
        slice.DW2.NumberOfReferencePicturesInInterPredictionList0 = 1;
        emit(mode); avc_buffers(true); emit(img); emit(fqm); emit(refs); emit(slice);
        // first_mb=0, P, PPS=0, frame_num=1, POC=2, default L0, delta=0, deblock=1
        insert<A>("00000141e24280", 4, true, 6);
    }
    static H::HCP_PIPE_MODE_SELECT_CMD pipe;
    static H::HCP_PIC_STATE_CMD pic;
    static H::HCP_FQM_STATE_CMD q;
    static H::HCP_SLICE_STATE_CMD s;
    pipe.DW1.CodecSelect = H::HCP_PIPE_MODE_SELECT_CMD::CODEC_SELECT_ENCODE;
    pipe.DW1.CodecStandardSelect = H::HCP_PIPE_MODE_SELECT_CMD::CODEC_STANDARD_SELECT_HEVC;
    pic.DW1.Framewidthinmincbminus1 = pic.DW1.Frameheightinmincbminus1 = 7;
    pic.DW2.CtbsizeLcusize = 2;
    pic.DW2.Maxtusize = 3;
    pic.DW2.Minpcmsize = pic.DW2.Maxpcmsize = 2;
    pic.DW2.ChromaSubsampling = 1;
    pic.DW4.PcmEnabledFlag = pic.DW4.PcmLoopFilterDisableFlag = 1;
    pic.DW34.PpsDeblockingFilterDisabledFlag = 1;
    q.DW1.IntraInter = q.DW1.Sizeid = q.DW1.ColorComponent = 0;
    for (int i=0; i<8; i++) q.Quantizermatrix[i] = 4096*65537;
    s.DW3.SliceType = H::HCP_SLICE_STATE_CMD::SLICE_TYPE_I_SLICE;
    s.DW3.Sliceqp = 26;
    s.DW3.Lastsliceofpic = s.DW3.Lastsliceoftile = s.DW3.Lastsliceoftilecolumn = 1;
    s.DW4.SliceHeaderDisableDeblockingFilterFlag = 1;
    s.DW4.Maxmergeidx = 4;
    s.DW7.HeaderInsertionEnable = s.DW7.SlicedataEnable = s.DW7.TailInsertionEnable = 1;
    s.DW7.Emulationbytesliceinsertenable = 1;
    using B = H::HCP_PAK_INSERT_OBJECT_CMD;
    for (unsigned ten=0; ten<2; ten++) {
        pic.DW5.PcmSampleBitDepthChromaMinus1 = pic.DW5.PcmSampleBitDepthLumaMinus1 = ten ? 9 : 7;
        pic.DW5.BitDepthChromaMinus8 = pic.DW5.BitDepthLumaMinus8 = ten ? 2 : 0;
        emit(pipe);
        if (session) hevc_buffers(false, ten);
        emit(pic); emit(q); emit(s);
        insert<B>(ten ? "0000000140010c01ffff02200000009000000000001e2c09" :
                        "0000000140010c01ffff01400000009000000000001e2c09", 6, false);
        insert<B>(ten ? "0000000142010102200000009000000000001ea0208104dcbb931997c1" :
                        "0000000142010101400000009000000000001ea0208105cbb931777c10", 6, false);
        insert<B>("000000014401c07180a480", 6, false);
        insert<B>("000000012601af", 6, true);
        if (session) {
            static H::HCP_REF_IDX_STATE_CMD refs;
            refs.Entries[0].DW0.ReferencePictureTbValue = 1;
            refs.Entries[0].DW0.BottomFieldFlag = 1;
            q.DW1.IntraInter = 1;
            s.DW3.SliceType = H::HCP_SLICE_STATE_CMD::SLICE_TYPE_P_SLICE;
            emit(pipe); hevc_buffers(true, ten); emit(pic); emit(q); emit(refs); emit(s);
            // TRAIL_R, POC=1, explicit RPS {-1}, default L0, merge=5, delta=0
            insert<B>("000000010201d09770", 6, true);
            q.DW1.IntraInter = 0;
            s.DW3.SliceType = H::HCP_SLICE_STATE_CMD::SLICE_TYPE_I_SLICE;
        }
    }
    return std::fflush(stdout) != 0;
}
