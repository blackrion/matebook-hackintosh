// SPDX-License-Identifier: MIT
// Test only. Build against intel/media-driver 8d86c52. Static storage zeros
// reserved arrays that the generated constructors leave untouched.
#include <cstdio>
#include <cstddef>
#include <initializer_list>
#include <cstdlib>
#include <cstring>
#define MOS_ZeroMemory(p,n) std::memset(p,0,n)
#include "mhw_vdbox_avp_hwcmd_xe_lpm_plus.cpp"
#include "mhw_vdbox_vdenc_hwcmd_xe_lpm_plus.h"
#include "mhw_vebox_hwcmd_xe_lpm_plus_next.cpp"
using A = mhw::vdbox::avp::xe_lpm_plus_base::v0::Cmd;
using V = mhw::vdbox::vdenc::xe_lpm_plus_base::v0::Cmd;
using E = mhw::vebox::xe_lpm_plus_next::Cmd;

template<class Packet> static void emit(const Packet &p) {
    static_assert(Packet::dwSize * 4 == sizeof p);
    if (std::fwrite(&p, sizeof p, 1, stdout) != 1) std::exit(1);
}

// Compare command constructors and the CSC substate against Intel field layouts.
// Inactive IECP blocks are zero in this offline model.
static int color() {
    for (unsigned ten : {0u,1u}) for (unsigned wide : {0u,1u}) {
        E::VEBOX_STATE_CMD state{};
        state.DW1.SinglePipeEnable = state.DW1.GlobalIecpEnable = 1;
        state.DW4.IecpStatePointerLow = 3;
        state.DW5.IecpStatePointerHigh = 3;
        emit(state);
        for (unsigned i : {0u,1u}) {
            E::VEBOX_SURFACE_STATE_CMD s{};
            s.DW1.SurfaceIdentification = i;
            s.DW2.Width = 1919;
            s.DW2.Height = 1079;
            s.DW3.TileMode = s.TILE_MODE_TILEF;
            s.DW3.SurfaceFormat = i ? (ten ? s.SURFACE_FORMAT_R10G10B10A2UNORMR10G10B10A2UNORMSRGB :
                                        s.SURFACE_FORMAT_B8G8R8A8UNORM) :
                                      (ten ? s.SURFACE_FORMAT_PLANAR42016 : s.SURFACE_FORMAT_PLANAR4208);
            s.DW3.InterleaveChroma = !i;
            s.DW3.SurfacePitch = s.DW7.DerivedSurfacePitch = i ? 7679 : (ten ? 3839 : 1919);
            s.DW4.YOffsetForU = i ? 0 : 1088;
            emit(s);
        }
        E::VEB_DI_IECP_CMD di{};
        di.DW1.EndingX = di.DW24.OutputEndingX = 1919;
        di.DW26.EndingY = 1079;
        di.DW2.CurrentFrameInputAddress = di.DW3.CurrentFrameInputAddressHigh = 1;
        di.DW12.CurrentFrameOutputAddress = di.DW13.CurrentFrameOutputAddressHigh = 2;
        emit(di);
        E::VEBOX_CSC_STATE_CMD c{};
        c.DW0.TransformEnable = 1;
        c.DW0.C0 = c.DW3.C3 = c.DW6.C6 = wide ? 76607 : 76309;
        c.DW2.C2 = wide ? 110443 : 117489;
        c.DW4.C4 = (wide ? -12325 : -13975) & 0x7ffff;
        c.DW5.C5 = (wide ? -42793 : -34925) & 0x7ffff;
        c.DW7.C7 = wide ? 140911 : 138438;
        c.DW8.C8 = 0;
        c.DW9.OffsetIn1 = 0xf800;
        c.DW10.OffsetIn2 = c.DW11.OffsetIn3 = 0xc000;
        uint32_t page[E::VEBOX_IECP_STATE_CMD::dwSize] = {};
        std::memcpy(reinterpret_cast<char *>(page)+offsetof(E::VEBOX_IECP_STATE_CMD,CscState),&c,sizeof c);
        if (std::fwrite(page,sizeof page,1,stdout) != 1) return 1;
    }
    return std::fflush(stdout) != 0;
}

int main(int argc, char **) {
    if (argc == 2) return color();
    constexpr uint64_t page = 0x100000;
    static A::AVP_PIPE_MODE_SELECT_CMD mode;
    static A::AVP_SURFACE_STATE_CMD surface;
    static A::AVP_PIPE_BUF_ADDR_STATE_CMD pipe;
    static A::AVP_IND_OBJ_BASE_ADDR_STATE_CMD ind;
    static A::AVP_PIC_STATE_CMD pic;
    static A::AVP_SEGMENT_STATE_CMD seg;
    static A::AVP_TILE_CODING_CMD tile;
    static A::AVP_BSD_OBJECT_CMD bsd;
    static V::VD_PIPELINE_FLUSH_CMD flush;
    mode.DW1.CodecStandardSelect = mode.CODEC_STANDARD_SELECT_AV1;
    surface.DW1.SurfacePitchMinus1 = 127;
    surface.DW2.YOffsetForUCbInPixel = 64;
    surface.DW3.DefaultAlphaValue = 65535;
    for (auto &ref : pipe.ReferenceFrameBufferBaseAddressRefaddr07)
        ref.DW0_1.BaseAddress = (page+3)*64;
    pipe.ReferenceFrameBufferBaseAddressAttributes.DW0.TileMode = 3;
    pipe.ReferenceFrameBufferBaseAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 8;
    pipe.DecodedOutputFrameBufferAddress.DW0_1.BaseAddress = page;
    pipe.DecodedOutputFrameBufferAddressAttributes.DW0.TileMode = 3;
    pipe.DecodedOutputFrameBufferAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 3;
#define BUFFER(field, n) \
    pipe.field.DW0_1.BaseAddress = (page+n)*64; \
    pipe.field##Attributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9
    BUFFER(CdfTablesInitializationBufferAddress, 6);
    BUFFER(BitstreamDecoderEncoderLineRowstoreReadWriteBufferAddress, 7);
    BUFFER(BitstreamDecoderEncoderTileLineRowstoreReadWriteBufferAddress, 8);
    BUFFER(IntraPredictionLineRowstoreReadWriteBufferAddress, 9);
    BUFFER(IntraPredictionTileLineRowstoreReadWriteBufferAddress, 10);
#undef BUFFER
    ind.AvpIndirectBitstreamObjectBaseAddress.DW0_1.BaseAddress = page+11;
    ind.AvpIndirectBitstreamObjectAccessUpperBound.DW0_1.BaseAddress = page+12;
    ind.AvpIndirectBitstreamObjectMemoryAddressAttributes.DW0.BaseAddressIndexToMemoryObjectControlStateMocsTables = 9;
    pic.DW1.FrameWidthInPixelMinus1 = pic.DW1.FrameHeightInPixelMinus1 = 63;
    pic.DW2.SequenceChromaSubsamplingFormat = pic.SEQUENCE_CHROMA_SUBSAMPLING_FORMAT_420;
    pic.DW2.SequenceEnableFilterIntraFlag = pic.DW2.SequenceEnableIntraEdgeFilterFlag = 1;
    pic.DW3.IntraonlyFlag = pic.DW3.ErrorResilientModeFlag = 1;
    pic.DW3.PrimaryReferenceFrameIdx = 7;
    pic.DW4.FrameCodedLosslessMode = seg.DW2.SegmentLosslessFlag = 1;
    seg.DW2.SegmentLumaYQmLevel = seg.DW2.SegmentChromaUQmLevel = seg.DW2.SegmentChromaVQmLevel = 15;
    tile.DW4.FirstTileInAFrame = tile.DW4.IslasttileofcolumnFlag = tile.DW4.IslasttileofrowFlag = 1;
    tile.DW4.IsstarttileoftilegroupFlag = tile.DW4.IsendtileoftilegroupFlag = 1;
    tile.DW4.IslasttileofframeFlag = tile.DW4.DisableFrameContextUpdateFlag = 1;
    tile.DW5.NumberOfActiveBePipes = 1;
    bsd.DW1.TileIndirectBsdDataLength = 20;
    bsd.DW2.TileIndirectDataStartAddress = 15;
    flush.DW1.AvpPipelineDone = flush.DW1.VdCommandMessageParserDone = flush.DW1.AvpPipelineCommandFlush = 1;
    for (unsigned ten = 0; ten < 2; ten++) {
        surface.DW2.SurfaceFormat = ten ? surface.SURFACE_FORMAT_P010 : surface.SURFACE_FORMAT_PLANAR4208;
        pic.DW2.SequencePixelBitDepthIdc = ten;
        emit(mode); emit(surface); emit(pipe); emit(ind); emit(pic);
        emit(seg); emit(tile); emit(bsd); emit(flush);
    }
    static E::VEBOX_STATE_CMD state;
    static E::VEBOX_SURFACE_STATE_CMD s;
    static E::VEBOX_TILING_CONVERT_CMD convert;
    state.DW1.SinglePipeEnable = 1;
    convert.DW1_2.InputAddress = page;
    convert.DW3_4.OutputAddress = page+4;
    for (auto format : {s.SURFACE_FORMAT_PLANAR4208, s.SURFACE_FORMAT_PLANAR42016, s.SURFACE_FORMAT_B8G8R8A8UNORM}) {
        for (unsigned direction = 0; direction < 2; direction++) {
            emit(state);
            for (unsigned i = 0; i < 2; i++) {
                bool tiled = i != direction, rgb = format == s.SURFACE_FORMAT_B8G8R8A8UNORM;
                unsigned pitch = rgb ? 256 : (!tiled && format == s.SURFACE_FORMAT_PLANAR4208 ? 64 : 128);
                s.DW1.SurfaceIdentification = i;
                s.DW2.Width = s.DW2.Height = 63;
                s.DW3.TileMode = tiled ? s.TILE_MODE_TILEF : s.TILE_MODE_LINEAR;
                s.DW3.InterleaveChroma = !rgb;
                s.DW3.SurfaceFormat = format;
                s.DW3.SurfacePitch = s.DW7.DerivedSurfacePitch = pitch-1;
                s.DW4.YOffsetForU = rgb ? 0 : 64;
                emit(s);
            }
            emit(convert);
        }
    }
    return std::fflush(stdout) != 0;
}
