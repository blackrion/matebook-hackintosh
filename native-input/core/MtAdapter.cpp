// SPDX-License-Identifier: MIT
#include "MtAdapter.hpp"

namespace flmh {
static int fixed(unsigned value, unsigned maximum) {
    if (value>maximum) value=maximum;
    return int((value*65536u+maximum/2)/maximum);
}

bool MtAdapter::send(const Gxtp7863Report &r,uint64_t nowUs) {
    Collection frame{};
    frame.scan=r.scan;
    frame.nowUs=nowUs;
    frame.button=r.click;
    frame.changes=button!=r.click ? 0x80 : 0;
    uint16_t next=0, held=0;
    Origin anchors[16]{};
    unsigned touches=0;
    const bool suppress=typing && typing->recent(nowUs,window);
    for (unsigned i=0; i<r.count; ++i) {
        const auto &c=r.contacts[i];
        if (!c.tip || !c.confident || c.areaMm2>=300) continue;
        // Hundredths of a mm. Hold new contacts in a 2 mm rim until
        // deliberate 1 mm displacement. Keep tracking drags into the rim.
        const unsigned bit=1u<<c.id;
        if (!(active&bit)) {
            if (suppress) continue;
            const unsigned x=c.x*11760u/3684, y=c.y*6960u/2176;
            if ((pending&bit) || x<200 || y<200 || x>11560 || y>6760) {
                auto &a=anchors[c.id];
                a=(pending&bit) ? origin[c.id] : Origin{uint16_t(x),uint16_t(y)};
                const int dx=int(x)-a.x, dy=int(y)-a.y;
                if (dx*dx+dy*dy<10000) {
                    held|=bit;
                    continue;
                }
            }
        }
        next|=1u<<c.id;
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
    for (unsigned i=0;i<16;i++) if (held&(1u<<i)) origin[i]=anchors[i];
    pending=held;
    active=next;
    button=r.click;
    return true;
}

bool MtAdapter::release() {
    // Power-on precedes HID publication. Only flush outstanding state,
    // including a partially delivered mouse/path pair.
    if (!active && !button && !pending && !deliveryFailed) return true;
    Gxtp7863Report empty{};
    empty.scan=lastScan;
    return send(empty,lastUs);
}

bool MtAdapter::expire(uint64_t nowUs) {
    return (!active && !button && !pending) || nowUs-lastUs<100000 || release();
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
    if ((active || pending || button) && uint16_t(r.scan-lastScan)>=0x8000) return false;
    if (!send(r,nowUs)) return false;
    lastScan=r.scan;
    lastUs=nowUs;
    return true;
}
}
