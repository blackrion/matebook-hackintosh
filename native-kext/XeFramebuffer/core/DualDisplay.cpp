// SPDX-License-Identifier: MIT
#include "DualDisplay.hpp"

namespace xe {
// Limited to digital EDID 1.3/1.4 and its first progressive base DTD.
// Extensions must checksum but cannot authorize a mode.
static bool externalMode(const uint8_t *p,unsigned n,ExternalPipe::Mode &mode) {
    const uint8_t header[]={0,255,255,255,255,255,255,0};
    if (!p || n<128 || __builtin_memcmp(p,header,8) || p[18]!=1 || (p[19]!=3 && p[19]!=4) ||
        !(p[20]&128u) || n!=128u*(1+p[126])) return false;
    for (unsigned i=0;i<n;i+=128) {
        unsigned sum=0;
        for (unsigned j=0;j<128;j++) sum+=p[i+j];
        if (sum&255u) return false;
    }
    auto d=p+54;
    unsigned w=d[2]+((d[4]&240u)<<4), h=d[5]+((d[7]&240u)<<4);
    unsigned hb=d[3]+((d[4]&15u)<<8), vb=d[6]+((d[7]&15u)<<8);
    unsigned x=d[8]+((d[11]&192u)<<2), dx=d[9]+((d[11]&48u)<<4);
    unsigned y=(d[10]>>4)+((d[11]&12u)<<2), dy=(d[10]&15u)+((d[11]&3u)<<4);
    unsigned clock=10u*(d[0]+256*d[1]);
    if (!w || !h || !clock || !dx || !dy || x+dx>hb || y+dy>vb || (d[17]&128u)) return false;
    mode={w,h,clock};
    return true;
}
void ExternalPipe::hpd(Port connector,bool connected,uint64_t ns) {
    if (ns<edge) return;
    edge=ns;
    port=connector;
    high=connected;
    state=Debouncing;
    // Invalidate old link completions immediately, even during a bouncing unplug.
    ++generation;
    allocated=false;
    pending=0;
    mode={};
}
bool ExternalPipe::settle(uint64_t ns,const uint8_t *edid,unsigned n,bool linkReady) {
    if (state!=Debouncing || ns<edge || ns-edge<debounceNs) return false;
    if (!high) state=Detached;
    else if (!linkReady || !externalMode(edid,n,mode)) state=Rejected;
    else { allocated=true; state=Active; }
    return true;
}
bool ExternalPipe::queueFlip(uint64_t id) {
    if (!allocated || !id || pending) return false;
    pending=id;
    return true;
}
bool ExternalPipe::complete(uint64_t epoch,uint64_t id) {
    if (epoch!=generation || !id || pending!=id) return false;
    pending=0;
    return true;
}
uint64_t InternalPipe::vblank(uint64_t sequence,uint64_t ns) {
    if (sequence<=lastSequence || (lastSequence && ns<=lastNs)) return 0;
    if (lastSequence) {
        uint64_t interval=(ns-lastNs)/(sequence-lastSequence);
        const auto period=PanelMode::frameNs*(120/mode.hz);
        uint64_t jitter=interval>period ? interval-period : period-interval;
        if (jitter>peak) peak=jitter;
        bank.add(FbCounters::intervals);
        bank.add(FbCounters::jitter_ns,jitter);
    }
    lastNs=ns;
    lastSequence=sequence;
    auto misses=pipe.vbl_miss(), late=pipe.late_prod();
    auto id=pipe.vblank(sequence);
    bank.add(FbCounters::vbl_miss,pipe.vbl_miss()-misses);
    bank.add(FbCounters::late_prod,pipe.late_prod()-late);
    if (id && pipe.latchedLate()) bank.add(FbCounters::late_flip);
    return id;
}
PanelPolicy::Choice PanelPolicy::update(Format format,bool selectiveUpdate,bool sinkReady,bool fbcReady) {
    // i915/display/intel_fbc.c, BSpec 50422. Selective update blocks FBC
    // even while PSR2 is exiting. A candidate never enables compression.
    Choice want=selectiveUpdate ? (sinkReady ? PSR2 : Off) :
        (format==BGRA8Opaque && fbcReady ? FbcCandidate : Off);
    if (selected!=Off && selected!=want) selected=Off;
    else selected=want;
    return selected;
}
}
