// SPDX-License-Identifier: MIT
#include "ColorPipeline.hpp"
namespace xe {
// Linux i915/display/intel_color.c ilk_csc_convert_ctm, ILK_CSC_COEFF_FP.
// Signed input, 3-bit exponent and rounded 9-bit magnitude at bits 11:3.
uint16_t ColorPipeline::coefficient(int32_t q) {
    uint32_t magnitude=q<0 ? 0u-uint32_t(q) : uint32_t(q);
    if (magnitude<8) return 0;
    unsigned exp=3, shift=4;
    while (shift<9 && magnitude>=(1u<<(shift+9))) { exp=(exp+7)&7; ++shift; }
    unsigned m=magnitude>=4*65536 ? 511 : (magnitude+(1u<<(shift-1)))>>shift;
    return uint16_t((q<0 ? 0x8000 : 0) | (exp<<12) | ((m>511?511:m)<<3));
}
// IntelXeFB.cpp planeNoarm/loadGammaLocked, IntelXeHdr.hpp packLinearDegamma.
// No FPU. Null tables mean exact identity at all native knots.
void ColorPipeline::encode(const uint16_t (*rgb)[1024], const uint32_t *linear,
                           const int32_t *ctm, uint32_t bootMode) {
    planeColor=1u<<13;
    gammaMode=(bootMode&~3u) | (3u<<30) | 1;
    for (unsigned i=0;i<1024;i++) {
        uint32_t packed=0;
        for (unsigned c=0;c<3;c++)
            packed=(packed<<10) | (rgb ? (rgb[c][i]*1023u+32767)/65535 : i);
        gamma[i]=packed;
    }
    for (unsigned i=0;i<129;i++) {
        uint32_t v=linear ? linear[i] : i<<17;
        degamma[i]=v>1u<<24 ? 1u<<24 : v;
    }
    degamma[129]=degamma[130]=degamma[128];
    for (unsigned i=0;i<3;i++) {
        auto at=[&](unsigned j)->uint32_t { return coefficient(ctm?ctm[3*i+j]:(i==j?65536:0)); };
        matrix[2*i]=(at(0)<<16)|at(1);
        matrix[2*i+1]=at(2)<<16;
    }
}
// Only called with the panel dark and a trained Pipe A. IntelXeFB.cpp
// stageCtm, pipeColorCommit, loadGammaLocked, IntelXeHdr.hpp writeDegammaRegs.
// PLANE_SURF is armed separately, after this complete state is staged.
bool ColorPipeline::restore(XeMMIO io, uint32_t savedCSC) const {
    if (!io.load || !io.store || planeColor!=0x2000 || (gammaMode&0xc0000003)!=0xc0000001 ||
        savedCSC==~0u || (io.read(0x70030)&0xfc)!=0x20 ||
        (io.read(0x60400)&0xff70000e)!=0x8a100006 || (io.read(0x60410)&0xee)!=0x40) return false;
    for (auto v:gamma) if (v>>30) return false;
    for (auto v:degamma) if (v>>27) return false;
    for (auto v:matrix) if (v&0x00070007) return false;
    io.write(0x701cc,planeColor);
    for (unsigned i=0;i<3;i++) io.write(0x49030+4*i,0);
    for (unsigned i=0;i<6;i++) io.write(0x49010+4*i,matrix[i]);
    for (unsigned i=0;i<3;i++) io.write(0x49040+4*i,0);
    io.write(0x4a484,0);
    io.write(0x4a484,1u<<10);
    for (auto v:degamma) io.write(0x4a488,v);
    io.write(0x4a484,0);
    io.write(0x4a400,0);
    io.write(0x4a400,1u<<15);
    for (auto v:gamma) io.write(0x4a404,v);
    io.write(0x4a400,0);
    for (unsigned i=0;i<3;i++) {
        io.write(0x4a420+4*i,1u<<16);
        io.write(0x4a430+4*i,1u<<16);
    }
    io.write(0x4a480,gammaMode);
    io.write(0x49028,savedCSC|(1u<<31));
    return true;
}
}
