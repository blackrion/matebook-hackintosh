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

int main() {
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
    emit(mode); emit(img); emit(fqm); emit(slice);
    using A = M::MFX_PAK_INSERT_OBJECT_CMD;
    insert<A>("000000016742c00af4f2", 5, false);
    insert<A>("0000000168ce3c80", 5, false);
    insert<A>("00000165b840a0", 4, true, 4);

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
        emit(pipe); emit(pic); emit(q); emit(s);
        insert<B>(ten ? "0000000140010c01ffff02200000009000000000001e2c09" :
                        "0000000140010c01ffff01400000009000000000001e2c09", 6, false);
        insert<B>(ten ? "0000000142010102200000009000000000001ea0208104dcbb931997c1" :
                        "0000000142010101400000009000000000001ea0208105cbb931777c10", 6, false);
        insert<B>("000000014401c07180a480", 6, false);
        insert<B>("000000012601af", 6, true);
    }
    return std::fflush(stdout) != 0;
}
