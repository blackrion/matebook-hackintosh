// SPDX-License-Identifier: MIT
#include "MtAdapter.hpp"

namespace flmh {
static int fixed(unsigned value, unsigned maximum) {
    if (value>maximum) value=maximum;
    return int((value*65536u+maximum/2)/maximum);
}

// On 25G342 a subsequent frame without the lifted paths lets
// mt_CleanupOldPaths advance BreakTouch to OutOfRange. GXTP can go
// silent after lift and reuse the same ID on the very next interrupt.
bool MtAdapter::finishLift() {
    if (!tailPending) return true;
    Collection tail{};
    tail.scan=lastScan;
    tail.nowUs=lastUs;
    tail.button=button;
    tailPending=!sink.emit(sink.context,tail);
    if (!tailPending) ++liftTails;
    return !tailPending;
}

bool MtAdapter::send(const Gxtp7863Report &r,uint64_t nowUs) {
    if (!finishLift()) return false;
    Collection frame{};
    frame.scan=r.scan;
    frame.nowUs=nowUs;
    frame.button=r.click;
    frame.changes=button!=r.click ? 0x80 : 0;
    uint16_t next=0, edges=0;
    unsigned touches=0;
    const bool suppress=typing && typing->recent(nowUs,window);
    for (unsigned i=0; i<r.count; ++i) {
        const auto &c=r.contacts[i];
        if (!c.tip) continue;
        // Keep a typing contact in the outer 1% suppressed until it lifts
        // or moves inward. Fresh edge taps and physical clicks stay native.
        const unsigned bit=1u<<c.id;
        const bool edge=c.x<=36 || c.x>=3648 || c.y<=21 || c.y>=2155;
        if (!(active&bit) && (suppress || (edge && (edgeHeld&bit)))) {
            if (edge) edges|=bit;
            continue;
        }
        if (!c.confident || c.areaMm2>=300) continue;
        next|=bit;
        auto &f=frame.children[frame.count++];
        f={unsigned(c.id)+1,fixed(c.x,3684),fixed(c.y,2176),true,0};
        const auto &old=previous[c.id];
        if (!(active & (1u<<c.id))) f.changes=7;
        else if (old.x!=f.x || old.y!=f.y) f.changes=4;
        frame.changes|=f.changes;
        frame.x+=f.x;
        frame.y+=f.y;
        ++touches;
    }
    if (touches) {
        frame.touch=true;
        frame.x/=int(touches);
        frame.y/=int(touches);
    }
    for (unsigned id=0; id<16; ++id) {
        if (!(active & ~next & (1u<<id))) continue;
        auto &up=frame.children[frame.count++];
        up=previous[id];
        up.touch=false;
        up.changes=3;
        frame.changes|=3;
    }
    const bool emit=sink.mode==EventSink::Mode::mt2 || frame.count || frame.changes || button;
    deliveryFailed=emit && !sink.emit(sink.context,frame);
    if (deliveryFailed)
        return false; // keep last delivered state for a retry
    for (unsigned i=0; i<touches; ++i)
        previous[frame.children[i].index-1]=frame.children[i];
    if (suppress && r.active && !next) ++typingOnlyFrames;
    // Commit the accepted break before attempting the independent tail.
    // A retry must never send a second break or repeat a button edge.
    tailPending=sink.mode==EventSink::Mode::mt2 && active && !next;
    edgeHeld=edges;
    active=next;
    button=r.click;
    lastScan=r.scan;
    lastUs=nowUs;
    return finishLift();
}

bool MtAdapter::release() {
    edgeHeld=0;
    // Power-on precedes HID publication. Only flush outstanding state,
    // including a partially delivered mouse/path pair.
    if (!finishLift()) return false;
    if (!active && !button && !deliveryFailed) return true;
    Gxtp7863Report empty{};
    empty.scan=lastScan;
    return send(empty,lastUs);
}

bool MtAdapter::expire(uint64_t nowUs) {
    // Silence alone is normal during a hold. Bound stuck state if the
    // final IRQ is lost. Explicit up, power loss and bus faults flush now.
    if (!finishLift()) return false;
    if ((!active && !button) || nowUs-lastUs<2500000) return true;
    Gxtp7863Report empty{};
    empty.scan=lastScan;
    if (!send(empty,nowUs)) return false;
    ++timeoutReleases;
    return true;
}

bool MtAdapter::update(const Gxtp7863Report &r, uint64_t nowUs) {
    if (r.count>5) return false;
    unsigned seen=0;
    for (unsigned i=0; i<r.count; ++i) {
        const auto &c=r.contacts[i];
        if (c.id>15 || (seen & (1u<<c.id))) return false;
        if (c.x>3684 || c.y>2176) return false;
        seen|=1u<<c.id;
    }
    if (!expire(nowUs)) return false;
    if ((active || button) && uint16_t(r.scan-lastScan)>=0x8000) return false;
    return send(r,nowUs);
}
}
