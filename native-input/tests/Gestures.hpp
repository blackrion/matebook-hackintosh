// SPDX-License-Identifier: MIT
#pragma once
#include "Classification.hpp"
#include <initializer_list>

template<class T> static void field(uint8_t *p,unsigned offset,T value) {
    memcpy(p+offset,&value,sizeof value);
}

// A process-local observer at MTDragManagerEventQueue::dispatch. No HID
// device, event injection or system preference changes. The chord binding
// and hand statistics are fixtures, not inferred by a live WindowServer.
struct TapQueue {
    alignas(16) uint8_t manager[0x80]{};
    unsigned calls=0, flags=0;
    double when=0;
    static void dispatch(TapQueue *q,const uint8_t *action,void *,int,const void *,
                         const void *,unsigned,unsigned,double time) {
        assert(le16(action)==0x43);
        ++q->calls;
        q->flags=read32(action+4);
        q->when=time;
    }
    TapQueue() {
        reinterpret_cast<void (*)(void *)>(plugin()+0x39954)(manager);
        static decltype(&dispatch) table[]={nullptr,nullptr,nullptr,dispatch};
        field(manager,0,table);
    }
};

static void tapReplay(unsigned fingers,unsigned duration,float motion=0) {
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter pad(encoder.sink());
    Gxtp7863Report r{};
    r.count=fingers;
    r.contacts[0]={0,true,true,1500,2175};
    r.contacts[1]={1,true,true,2100,2175};
    TapQueue queue;
    auto *hid=plugin(), *mt=framework();
    alignas(16) uint8_t cycle[0x520]{}, hand[0x200]{}, movement[0x200]{};
    field(cycle,0,hid+0x577c8); // MTChordCyclingTrackpad vtable
    field(cycle,0x188,&queue);
    cycle[0x190]=1; // exercise the optional lower timing bound
    reinterpret_cast<void (*)(void *,int)>(hid+0x34728)(cycle+0x170,1000);
    field(movement,0xf4,motion);
    // Preselected primary click chord or secondary click. The real
    // handler decides whether to dispatch, including the timing predicate.
    alignas(8) uint8_t action[8]{};
    action[0]=0x43;
    field(action,4,fingers<<8);
    field(cycle,0x330,action);
    field(cycle,0x338,action+8);
    field(cycle,0x340,action+8);
    field(cycle,0x408,fingers);
    field(cycle,0x40c,fingers);
    field(cycle,0x410,fingers);
    double start=0, end=0;
    for (unsigned ms=0;;ms=duration<=30 || ms+8>=duration ? duration : ms+8) {
        if (ms==duration) r.count=0;
        r.scan=10000+10*ms;
        assert(pad.update(r,1000000+1000*ms));
        const auto &frame=log.last;
        assert(frame.bytes[16]==fingers);
        alignas(16) uint8_t device[8192]{}, rep[4096]{}, contacts[192]{};
        device[0x64]=1;
        using Parse=bool (*)(const uint8_t *,int,void *,void *);
        assert(reinterpret_cast<Parse>(mt+0x1122f)(frame.bytes,frame.size,rep,device));
        end=read32(rep)/1000.;
        if (!ms) start=end;
        for (unsigned i=0;i<fingers;i++) {
            const int16_t edges[]={7869,-7356,9956,-174};
            using Convert=void (*)(const int16_t *,void *,const void *,uint64_t,unsigned,double);
            auto *c=contacts+96*i;
            reinterpret_cast<Convert>(mt+0x16ed0)(edges,c,rep+0x74+30*i,log.frames,0,end);
            assert(read32(c+20)==(!ms ? 3u : r.count ? 4u : 5u));
            checkFinger(c);
            if (!ms) memcpy(hand+0xcc,c+0x5c,4);
        }
        using Touching=bool (*)(void *,void *,int);
        assert(reinterpret_cast<Touching>(hid+0x39b2a)(queue.manager,contacts,fingers)==bool(r.count));
        if (!r.count) break;
    }
    field(hand,8,end);
    for (unsigned offset:{0x48,0x50,0x108}) field(hand,offset,start);
    hand[0xba]=uint8_t(fingers);
    const bool expected=duration>20 && duration<250 && motion<=80;
    using Handle=void (*)(void *,void *,void *,void *,bool,bool);
    reinterpret_cast<Handle>(hid+0x379d0)(cycle,hand,movement,nullptr,true,false);
    assert(queue.calls==unsigned(expected));
    if (expected) assert(queue.when==end && queue.flags==(fingers<<8));
    if (duration==30) assert(log.frames==2);
    std::printf("PASS %u-finger %u ms motion %.1f: %u plugin dispatches (configured chord)\n",
                fingers,duration,motion,queue.calls);
}

static void holdAndClock() {
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter pad(encoder.sink());
    Gxtp7863Report r{};
    r.count=1;
    r.contacts[0]={0,true,true,0,2176};
    r.scan=65500;
    assert(pad.update(r,1000));
    auto &f=log.last;
    auto *p=f.bytes+22;
    assert(p[1]==3 && !read32(p+8));
    r.click=true;
    ++r.contacts[0].x;
    assert(pad.update(r,9000) && f.buttonChanged && f.mouse[1]);
    assert(p[1]==4 && le16(p+8)==40 && read32(f.bytes+4)==6558);
    assert(pad.expire(509000) && log.frames==2);
    ++r.contacts[0].x;
    r.scan+=5000;
    assert(pad.update(r,509000) && p[1]==4 && p[2]==2 && le16(p+8)==1);
    assert(!f.buttonChanged && f.mouse[1] && read32(f.bytes+4)==7058);
    r.click=false;
    --r.contacts[0].y;
    r.scan+=2;
    assert(pad.update(r,509200) && f.buttonChanged && !f.mouse[1]);
    assert(le16(p+10) && read32(f.bytes+4)==7059);
    r.scan+=78;
    assert(pad.update(r,517000) && !read32(p+8) && read32(f.bytes+4)==7066);
    r.count=0;
    assert(pad.update(r,517000) && p[1]==5 && !read32(p+8));
    Typing clock;
    clock.press(518000);
    pad.bindTyping(clock);
    r.count=r.active=1;
    r.click=true;
    assert(pad.update(r,519000) && !f.bytes[16] && f.buttonChanged && f.mouse[1]);
    assert(pad.typingOnlyFrames==1 && !pad.timeoutReleases);
    std::puts("PASS corner press, duplicate scan, 500 ms drag hold, sub-ms catch-up, stop and lift");
}

// Exercise the event constructors independently from gesture selection.
// Observe events before the plugin releases them, never post to the system.
struct LocalDispatcher {
    alignas(16) uint8_t state[0x300]{};
    unsigned pointers=0, scrolls=0;
    static void observe(LocalDispatcher *self,void *event,unsigned) {
        using Type=unsigned (*)(void *);
        auto type=reinterpret_cast<Type>(plugin()+0x4809a)(event);
        if (type==17) ++self->pointers;
        else { assert(type==6); ++self->scrolls; }
    }
    LocalDispatcher() {
        static decltype(&observe) table[]={nullptr,nullptr,nullptr,nullptr,nullptr,observe};
        field(state,0,table);
    }
    void check(float vertical) {
        using Scroll=void (*)(void *,int,int,int,bool,bool,float,bool);
        auto scroll=reinterpret_cast<Scroll>(plugin()+0x1fc1a);
        scroll(state,int(vertical),0,0,false,false,0,false);
        assert(!scrolls);
        state[0x22c]=1;
        scroll(state,int(vertical),0,0,false,false,0,false);
        assert(scrolls==1);
        using Point=void (*)(void *,int,int,unsigned,uint64_t,bool,unsigned);
        auto point=reinterpret_cast<Point>(plugin()+0x1fb4e);
        for (unsigned mask:{0,1,1,0,2,2,0}) point(state,0,0,mask,100,false,0);
        assert(pointers==4);
        std::puts("PASS local 25G342 IOHIDEvent scroll and four primary/secondary button edges");
    }
};
