// SPDX-License-Identifier: MIT
#include "Mt2Report.hpp"

namespace flmh {
static void put16(uint8_t *p,uint16_t value) {
    p[0]=uint8_t(value);
    p[1]=uint8_t(value>>8);
}

// The live 641 surface descriptor supplies signed edges, independent of mm size.
static int position(int fixed,int low,int high) {
    return low+int((unsigned(fixed)*unsigned(high-low)+32768u)>>16);
}

bool Mt2Encoder::encode(const Collection &f) {
    if (!output.emit || f.count>10) return false;
    Mt2Report report{};
    auto *h=report.bytes;
    // Preserve 100 us fractions. After a long gap the 16-bit scan epoch is ambiguous.
    uint64_t ticks=uint16_t(f.scan-scan);
    if (!initialized) ticks=f.scan;
    else if (f.nowUs-lastUs>=100000 || ticks>=0x8000)
        ticks=(f.nowUs-lastUs)/100;
    const uint64_t elapsed=ticks+fraction;
    const uint32_t time=milliseconds+uint32_t(elapsed/10);
    h[0]=0x44;
    h[1]=sequence;
    h[2]=Mt2Report::header;
    h[3]=2;
    put16(h+4,uint16_t(time));
    put16(h+6,uint16_t(time>>16));
    h[16]=uint8_t(f.count);
    h[17]=Mt2Report::stride;
    report.size=Mt2Report::header+f.count*Mt2Report::stride;
    report.buttonChanged=(f.changes&0x80)!=0;
    report.mouse[1]=f.button;
    for (unsigned i=0;i<f.count;++i) {
        const auto &finger=f.children[i];
        auto *p=h+Mt2Report::header+i*Mt2Report::stride;
        p[0]=uint8_t(finger.index);
        p[1]=!finger.touch ? 5 : (finger.changes&2) ? 3 : 4;
        put16(p+4,uint16_t(position(finger.x,-7356,7869)));
        put16(p+6,uint16_t(position(65536-finger.y,-174,9956)));
        // GXTP7863 supplies no calibrated ellipse, force or velocity.
    }
    if (!output.emit(output.context,report)) return false;
    milliseconds=time;
    fraction=uint8_t(elapsed%10);
    scan=f.scan;
    lastUs=f.nowUs;
    initialized=true;
    ++sequence;
    return true;
}
}
