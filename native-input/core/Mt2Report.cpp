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

// 25G342 divides by 8, then normalizes against the same D9 span as
// position. Round in microseconds, retaining direction below one LSB.
static uint16_t velocity(int delta,uint64_t us) {
    if (!delta) return 0;
    const unsigned magnitude=unsigned(delta<0 ? -delta : delta);
    uint64_t v=(magnitude*80000ull+us/2)/us;
    if (!v) v=1;
    if (delta<0) return uint16_t(v>32768 ? -32768 : -int(v));
    return uint16_t(v>32767 ? 32767 : v);
}

bool Mt2Encoder::encode(const Collection &f) {
    if (!output.emit || f.count>10) return false;
    // Reserve continuing paths first, even when GXTP reorders slots. A lift
    // keeps its old label but frees that label for a replacement in this frame.
    Path next[17]{};
    unsigned used=0, seen=0;
    for (unsigned i=0;i<f.count;++i) {
        const auto &finger=f.children[i];
        const unsigned id=finger.index;
        if (!id || id>16 || (seen&(1u<<id))) return false;
        seen|=1u<<id;
        if (finger.touch && previous[id].identity) {
            next[id].identity=previous[id].identity;
            used|=1u<<next[id].identity;
        }
    }
    Mt2Report report{};
    auto *h=report.bytes;
    // Prefer the sensor clock over IRQ scheduling jitter. Duplicate,
    // discontinuous or stale scans use monotonic host time instead.
    const uint64_t host=f.nowUs-lastUs;
    const unsigned ticks=uint16_t(f.scan-scan);
    const uint64_t dt=ticks && ticks<1000 && host<100000 ? ticks*100u : host;
    const uint64_t elapsed=initialized ? elapsedUs+dt : f.scan*100u;
    // Keep sub-ms bursts ordered without permanently adding the rounding
    // error. The on-wire low word wraps naturally after ~49.7 days.
    uint64_t time=elapsed/1000;
    if (initialized && time<=milliseconds) time=milliseconds+1;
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
        auto &path=next[finger.index];
        const auto &old=previous[finger.index];
        // No anatomical labels in ID 4. Prefer non-thumb identities.
        if (finger.touch && !path.identity) {
            static constexpr uint8_t order[]={2,3,4,5,1};
            for (auto label:order) {
                if (used&(1u<<label)) continue;
                path.identity=label;
                used|=1u<<label;
                break;
            }
        }
        p[2]=finger.touch ? path.identity : old.identity;
        if (!p[2]) return false;
        path.x=int16_t(position(finger.x,-7356,7869));
        path.y=int16_t(position(65536-finger.y,-174,9956));
        put16(p+4,uint16_t(path.x));
        put16(p+6,uint16_t(path.y));
        if (p[1]==4 && old.identity) {
            put16(p+8,velocity(path.x-old.x,dt ? dt : 1000));
            put16(p+10,velocity(path.y-old.y,dt ? dt : 1000));
        }
        // Binary proxies only. ID 4 has no ellipse or pressure channels.
        // Leave margin above the strict 0.60 tap threshold.
        if (finger.touch) {
            put16(p+18,256); // binary size 1.0 supplies the in-range transition
            put16(p+20,192);
        }
    }
    if (!output.emit(output.context,report)) return false;
    for (unsigned id=1;id<=16;++id) previous[id]=next[id];
    milliseconds=time;
    elapsedUs=elapsed;
    scan=f.scan;
    lastUs=f.nowUs;
    initialized=true;
    ++sequence;
    return true;
}
}
