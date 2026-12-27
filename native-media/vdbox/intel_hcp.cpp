// SPDX-License-Identifier: MIT
// Test-only oracle. Compile directly against the two Intel 8d86c52 headers.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define MEDIA_CLASS_DEFINE_END(name)
#define MOS_ZeroMemory(p,n) std::memset(p,0,n)
#include "mhw_vdbox_hcp_hwcmd_xe_lpm_plus.h"
#include "mhw_vdbox_vdenc_hwcmd_xe_lpm_plus.h"
using H = mhw::vdbox::hcp::xe_lpm_plus_base::v0::Cmd;
using V = mhw::vdbox::vdenc::xe_lpm_plus_base::v0::Cmd;

template<class Packet> static void emit(const Packet &p) {
    static_assert(Packet::dwSize * 4 == sizeof p);
    if (std::fwrite(&p, sizeof p, 1, stdout) != 1) std::exit(1);
}

int main() {
    constexpr uint64_t page = 0x100000;
    static H::HCP_PIPE_MODE_SELECT_CMD mode;
    static H::HCP_SURFACE_STATE_CMD surface;
    static H::HCP_PIPE_BUF_ADDR_STATE_CMD pipe;
    static H::HCP_IND_OBJ_BASE_ADDR_STATE_CMD ind;
    static H::HCP_PIC_STATE_CMD pic;
    static H::HCP_SLICE_STATE_CMD slice;
    static H::HCP_BSD_OBJECT_CMD bsd;
    static V::VD_PIPELINE_FLUSH_CMD flush;
    surface.DW1.SurfacePitchMinus1 = 127;
    surface.DW2.YOffsetForUCbInPixel = 64;
    surface.DW3.DefaultAlphaValue = 65535;
    pipe.DecodedPicture.DW0_1.BaseAddress = page;
    pipe.DecodedPictureMemoryAddressAttributes.DW0.TileMode = 3;
    pipe.DecodedPictureMemoryAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 3;
#define ROW(field, i) \
    pipe.field.DW0_1.BaseAddress = (page+i)*64; \
    pipe.field##MemoryAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9
    ROW(DeblockingFilterLineBuffer, 3);
    ROW(DeblockingFilterTileLineBuffer, 4);
    ROW(DeblockingFilterTileColumnBuffer, 5);
    ROW(MetadataLineBuffer, 6);
    ROW(MetadataTileLineBuffer, 7);
    ROW(MetadataTileColumnBuffer, 8);
    ROW(SaoLineBuffer, 9);
    ROW(SaoTileLineBuffer, 10);
    ROW(SaoTileColumnBuffer, 11);
    ROW(CurrentMotionVectorTemporalBuffer, 12);
#undef ROW
    for (auto &ref : pipe.ReferencePictureBaseAddressRefaddr07) ref.DW0_1.BaseAddress = page*64;
    pipe.ReferencePictureBaseAddressMemoryAddressAttributes.DW0.TileMode = 3;
    pipe.ReferencePictureBaseAddressMemoryAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 8;
    ind.HcpIndirectBitstreamObjectBaseAddress.DW0_1.BaseAddress = page+13;
    ind.HcpIndirectBitstreamObjectAccessUpperBound.DW0_1.BaseAddress = page+15;
    ind.HcpIndirectBitstreamObjectMemoryAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9;
    pic.DW1.Framewidthinmincbminus1 = pic.DW1.Frameheightinmincbminus1 = 7;
    pic.DW2.CtbsizeLcusize = 2;
    pic.DW2.Maxtusize = 3;
    pic.DW2.Minpcmsize = pic.DW2.Maxpcmsize = 2;
    pic.DW2.ChromaSubsampling = 1;
    pic.DW4.PcmEnabledFlag = pic.DW4.PcmLoopFilterDisableFlag = 1;
    slice.DW3.SliceType = 2;
    slice.DW3.Sliceqp = 26;
    slice.DW3.Lastsliceofpic = slice.DW3.Lastsliceoftile = slice.DW3.Lastsliceoftilecolumn = 1;
    slice.DW4.SliceHeaderDisableDeblockingFilterFlag = 1;
    slice.DW4.Maxmergeidx = 4;
    slice.DW5.Sliceheaderlength = 3;
    flush.DW1.HevcPipelineDone = flush.DW1.VdCommandMessageParserDone = flush.DW1.HevcPipelineCommandFlush = 1;
    for (unsigned depth = 8; depth <= 10; depth += 2) {
        surface.DW2.SurfaceFormat = depth == 8 ? H::HCP_SURFACE_STATE_CMD::SURFACE_FORMAT_PLANAR4208 :
                                                H::HCP_SURFACE_STATE_CMD::SURFACE_FORMAT_P010;
        pic.DW5.PcmSampleBitDepthChromaMinus1 = pic.DW5.PcmSampleBitDepthLumaMinus1 = depth-1;
        pic.DW5.BitDepthChromaMinus8 = pic.DW5.BitDepthLumaMinus8 = depth-8;
        bsd.DW1.IndirectBsdDataLength = 3 + 4*(2 + 1536*depth/8) + 2;
        emit(mode); emit(surface); emit(pipe); emit(ind);
        emit(pic); emit(slice); emit(bsd); emit(flush);
    }
    return std::fflush(stdout) != 0;
}
