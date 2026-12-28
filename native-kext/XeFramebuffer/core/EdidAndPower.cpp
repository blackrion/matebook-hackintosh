// SPDX-License-Identifier: MIT
#include "EdidAndPower.hpp"
namespace xe {
static bool checksum(const uint8_t *p,unsigned n) {
    unsigned sum=0;
    while (n--) sum+=*p++;
    return !(sum&255);
}
static unsigned le(const uint8_t *p) { return p[0] | (unsigned(p[1])<<8); }
// DRM drm_edid.c drm_mode_displayid_detailed and drm_displayid.c validate_displayid.
// EDID 1.4 base DTD's 16-bit 10 kHz clock cannot express the EDO142 120 Hz mode.
bool PanelEDID::parse(const uint8_t *p,unsigned n) {
    clockKHz=0;
    const uint8_t header[]={0,255,255,255,255,255,255,0};
    if (!p || n<128 || __builtin_memcmp(p,header,8) || p[18]!=1 || p[19]!=4 ||
        (p[20]&0xf0)!=0xb0 || n!=128u*(p[126]+1) || !checksum(p,128)) return false;
    unsigned found=0;
    for (unsigned i=128;i<n;i+=128) {
        auto b=p+i;
        if (!checksum(b,128)) return false;
        if (b[0]!=0x70) continue;
        unsigned end=5+b[2];
        if (end>=127 || !checksum(b+1,end)) return false;
        for (unsigned j=5;j<end;) {
            if (!b[j]) {
                while (j<end) if (b[j++]) return false;
                break;
            }
            if (end-j<3 || b[j+2]>end-j-3) return false;
            unsigned tag=b[j], length=b[j+2];
            j+=3;
            if ((tag==0x22 && b[1]==0x20) || (tag==3 && (b[1]>>4)==1)) {
                if (!length || length%20) return false;
                for (unsigned k=0;k<length;k+=20) {
                    auto t=b+j+k;
                    unsigned khz=(le(t)+(unsigned(t[2])<<16)+1)*(tag==3?10:1);
                    if (!(t[3]&0x10) && le(t+4)==2879 && le(t+6)==369 &&
                        (le(t+8)&32767)==155 && le(t+10)==31 && le(t+12)==1919 &&
                        le(t+14)==127 && (le(t+16)&32767)==23 && le(t+18)==5 &&
                        khz>=798710 && khz<=798730) found=khz;
                }
            }
            j+=length;
        }
    }
    clockKHz=found;
    return found!=0;
}
// IntelXeFB.cpp powerApply, blank and resume. Link training, PSR exit,
// plane quiescence and backlight are synchronous owner operations.
// A failed restore keeps flips blocked and never reveals an old frame.
bool DisplayPower::setPowerState(unsigned to, Link link) {
    if (to>On || !link.step) return false;
    if (to==state && !blocked) return true;
    auto step=[&](Step s){ return link.step(link.ctx,s,image); };
    if (state==On) {
        image.coefficients=0;
        if (!step(Save) || !image.mode.valid()) return false;
        previous=image.color;
        if ((image.coefficients && !image.color.stageCTM(image.ctm,image.coefficients)) ||
            !step(ExitPSR)) {
            image.color=previous;
            return false;
        }
        blocked=true;
        if (!step(StopFlips) || !step(Dark)) return false;
        state=Blank;
    }
    if (to==Sleep) {
        if (!step(Down)) return false;
        state=Sleep;
        trainedBlank=false;
    } else if (state==Sleep || to==On) {
        // XeGraphics requests Sleep -> Blank to recover GOP before GuC boot.
        // Keep that trained link for the immediate Blank -> On transition.
        if (!trainedBlank && !step(Train)) return false;
        trainedBlank=to==Blank;
        state=Blank;
        if (to==On) {
            auto old=image.generation;
            if (!step(Restore) || !step(FreshLatch) || image.generation<=old || !step(Light))
                return false;
            state=On;
        }
    }
    blocked=false;
    return true;
}
}
