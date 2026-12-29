// SPDX-License-Identifier: MIT
#pragma once
#include "Classification.hpp"
#include <initializer_list>
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>

template<class T> static void field(uint8_t *p,unsigned offset,T value) {
    memcpy(p+offset,&value,sizeof value);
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


extern "C" CFTypeID _CFRuntimeRegisterClass(const void *);
extern "C" void *_CFRuntimeCreateInstance(void *,CFTypeID,long,const void *);
extern "C" int IOHIDEventGetType(void *);
extern "C" long IOHIDEventGetIntegerValue(void *,int);
extern "C" CFArrayRef IOHIDEventGetChildren(void *);

struct Events {
    unsigned down[3]{}, up=0, mask=0, moves=0, drags=0;
    unsigned scroll[2]{}, dock[4]{}, pinch=0, rotate=0, smart=0;
    void record(void *event,bool child=false) {
        const int type=IOHIDEventGetType(event);
        auto value=[&](int index){return IOHIDEventGetIntegerValue(event,(type<<16)+index);};
        // Count final pointer/scroll output only, not the parser children
        // from which the dispatcher constructed those same events.
        if (!child && type==17) {
            unsigned next=unsigned(value(3));
            assert(next<=2);
            if (next!=mask) {
                if (next) ++down[next];
                else ++up;
                mask=next;
            }
            if (value(0) || value(1)) {
                ++moves;
                if (mask) ++drags;
            }
        }
        if (!child && type==6)
            for (int i=0;i<2;i++) scroll[i]+=value(i)!=0;
        if (type==23 && value(1)>=1 && value(1)<=3) ++dock[value(1)];
        if (type==7) ++pinch;
        if (type==5) ++rotate;
        if (type==22) ++smart;
        if (auto a=IOHIDEventGetChildren(event))
            for (CFIndex i=0;i<CFArrayGetCount(a);i++)
                record(const_cast<void *>(CFArrayGetValueAtIndex(a,i)),true);
    }
};

// UUID-locked 25G342 x86_64 ABI. Only the service shell is local. No open
// hardware, system event injection, preference writes or analytics. Use
// the plugin's own path state, hand classifiers, bindings and timers.
struct Replay {
    enum Profile { boot, secondary, rightCorner, threeDrag, tapDrag, vertical, noClick };
    alignas(16) uint8_t manager[0x400]{}, dispatcher[0x230]{};
    alignas(16) uint8_t alg[0x5000]{}, parsed[0x4000]{};
    void *managerTable[128]{}, *dispatchTable[32]{};
    uint8_t *dev=nullptr, *hid=plugin(), *mt=framework();
    Events events;
    bool omitTail=false;
    unsigned tails=0, outOfRange=0;
    uint8_t sequence=0;
    Mt2Encoder encoder{{this,emit}};
    MtAdapter pad{encoder.sink()};
    uint64_t ms=1000;

    // Second, read-only subscriber to the same contact callback list.
    static int contacts(void *,const uint8_t *paths,int count,double,uint64_t,Replay *r) {
        for (int i=0;i<count;i++)
            r->outOfRange+=read32(paths+i*96+20)==7;
        return 0;
    }
    static void noop() {}
    static bool supported() { return true; }
    static void *device(Replay *r) { return r->dev; }
    static void observe(uint8_t *d,void *event,unsigned) {
        Replay *owner;
        memcpy(&owner,d+0x10,sizeof owner);
        owner->events.record(event);
    }

    explicit Replay(Profile profile=boot) {
        // CF-backed storage so the real parser can retain/release its device.
        static const void *cls[16]={nullptr,"FLMHReplayDevice"};
        static const auto id=_CFRuntimeRegisterClass(cls);
        dev=static_cast<uint8_t *>(_CFRuntimeCreateInstance(nullptr,id,8192,nullptr));
        assert(dev);
        field(dev,0x5c,11760);
        field(dev,0x60,6959);
        dev[0x18]=dev[0x28]=dev[0x870]=dev[0x64]=1; // actuation, force, built-in, LE
        field(dev,0x98,alg);
        field(dev,0x188,parsed);
        reinterpret_cast<void (*)(void *)>(mt+0x16c65)(alg); // mt_InitPathLifeCycles
        const int16_t edges[]={7869,-7356,9956,-174};
        memcpy(alg+0x178,edges,sizeof edges);

        memcpy(managerTable,hid+0x56bc0,sizeof managerTable);
        field(manager,0,managerTable);
        field(manager,8,1);
        field(manager,0x20,dispatcher);
        field(manager,0xac,1000);
        field(manager,0xb0,39);
        field(manager,0xb8,dispatch_get_main_queue());
        managerTable[0x50/8]=reinterpret_cast<void *>(device);
        // Suppress publishing properties, service reset and live config reload.
        for (int slot:{0x260,0x278,0x2b8}) managerTable[slot/8]=reinterpret_cast<void *>(noop);
        for (int slot:{0x2f8,0x300}) managerTable[slot/8]=reinterpret_cast<void *>(supported);

        // The dispatcher keeps its real handleEvent and dispatchPointingEvent.
        // Only dispatchEvent (the outgoing system sink) is replaced.
        memcpy(dispatchTable,hid+0x562a0,sizeof dispatchTable);
        dispatchTable[5]=reinterpret_cast<void *>(observe);
        field(dispatcher,0,dispatchTable);
        field(dispatcher,8,1);
        field(dispatcher,0x10,this);
        field(dispatcher,0x30,dev);
        field(dispatcher,0x48,dispatch_get_main_queue());
        field(dispatcher,0x1d8,dispatcher+0x1e0);
        field(dispatcher,0x1f0,dispatcher+0x1f0);
        field(dispatcher,0x1f8,dispatcher+0x1f0);
        field(dispatcher,0x228,60.f);
        dispatcher[0x22c]=1;
        dispatcher[0x1d0]=6;

        using Register=bool (*)(void *,void *,void *);
        assert(reinterpret_cast<Register>(mt+0x12f6e)(dev,hid+0x25064,this));
        assert(reinterpret_cast<Register>(mt+0x12f6e)(dev,reinterpret_cast<void *>(contacts),this));
        assert(reinterpret_cast<Register>(mt+0x1434f)(dev,hid+0x2aba8,this));
        assert(reinterpret_cast<Register>(mt+0x144bf)(dev,hid+0x2ab2e,this));
        auto prefs=CFDictionaryCreateMutable(nullptr,0,&kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
        auto pref=[&](CFStringRef key,int v) {
            auto val=CFNumberCreate(nullptr,kCFNumberIntType,&v);
            CFDictionarySetValue(prefs,key,val);
            CFRelease(val);
        };
        for (auto key:{CFSTR("TrackpadScroll"),CFSTR("TrackpadMomentumScroll"),
                       CFSTR("TrackpadHorizScroll"),CFSTR("TrackpadPinch"),CFSTR("TrackpadRotate"),
                       CFSTR("TrackpadHandResting"),CFSTR("TrackpadTwoFingerDoubleTapGesture")})
            pref(key,1);
        for (auto key:{CFSTR("TrackpadThreeFingerHorizSwipeGesture"),CFSTR("TrackpadFourFingerHorizSwipeGesture"),
                       CFSTR("TrackpadFourFingerVertSwipeGesture"),CFSTR("TrackpadFourFingerPinchGesture"),
                       CFSTR("TrackpadFiveFingerPinchGesture")}) pref(key,2);
        pref(CFSTR("Clicking"),profile!=noClick);
        pref(CFSTR("TrackpadRightClick"),profile==secondary);
        pref(CFSTR("TrackpadCornerSecondaryClick"),profile==secondary ? 0 : profile==rightCorner ? 2 : 1);
        pref(CFSTR("TrackpadThreeFingerDrag"),profile==threeDrag);
        pref(CFSTR("Dragging"),profile==tapDrag);
        pref(CFSTR("TrackpadThreeFingerVertSwipeGesture"),profile==vertical ? 2 : 0);
        field(manager,0x168,prefs);
        for (int offset:{0x2ad20,0x2d6a8,0x2e786,0x2f18c})
            reinterpret_cast<void (*)(void *)>(hid+offset)(manager);
        // MTParser::clear stamps real time. The 0x38ebb guard compares
        // against MTAbsoluteTimeGetCurrent, independent of the wire clock.
        usleep(300000);
    }
    Replay(const Replay &)=delete;
    ~Replay() {
        reinterpret_cast<void (*)(void *)>(hid+0x2adc0)(manager);
        reinterpret_cast<void (*)(void *,bool)>(hid+0x20c66)(dispatcher,false);
        void *parser, *prefs;
        memcpy(&parser,manager+0x160,sizeof parser);
        memcpy(&prefs,manager+0x168,sizeof prefs);
        reinterpret_cast<void (*)(void *)>(hid+0x5e40)(parser);
        CFRelease(prefs);
        CFRelease(dev);
    }
    static bool emit(void *ctx,const Mt2Report &wire) {
        auto &r=*static_cast<Replay *>(ctx);
        using Process=void (*)(void *,const void *,int);
        auto process=reinterpret_cast<Process>(r.mt+0xc4f3);
        if (wire.buttonChanged) process(r.dev,wire.mouse,8);
        if (!wire.bytes[16]) {
            assert(wire.size==22);
            ++r.tails;
            if (r.omitTail) return true;
        }
        auto f=wire;
        if (r.omitTail) f.bytes[1]=r.sequence; // contiguous Boot #6 sequence
        assert(f.bytes[1]==r.sequence);
        ++r.sequence;
        process(r.dev,f.bytes,f.size);
        return true;
    }
    void sample(int n,int x=1800,int y=1100,bool button=false,int spacing=280,int twist=0) {
        Gxtp7863Report r{};
        r.scan=uint16_t(ms*10);
        r.count=n;
        r.click=button;
        for (int j=0;j<n;j++) {
            int px=x+(2*j+1-n)*spacing, py=y+(j%2 ? 1 : -1)*twist;
            r.contacts[j]={uint8_t(j),true,true,uint16_t(px),uint16_t(py)};
            r.active|=1u<<j;
        }
        assert(pad.update(r,ms*1000));
    }
    void tap(int fingers,int duration) {
        auto start=ms;
        sample(fingers);
        if (duration>30) while (ms+8<start+duration) { ms+=8; sample(fingers); }
        ms=start+duration;
        sample(0);
        ms+=88;
    }
    void finishTimer() {
        for (int i=0;i<25;i++) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.1,false);
            if (!events.mask && events.up) break;
        }
        assert(!events.mask);
    }
};

static void tailRetry() {
    struct Sink {
        Capture capture;
        bool reject=true;
    } sink;
    Mt2Encoder encoder({&sink,[](void *ctx,const Mt2Report &f) {
        auto &s=*static_cast<Sink *>(ctx);
        if (!f.bytes[16] && s.reject) { s.reject=false; return false; }
        return Capture::emit(&s.capture,f);
    }});
    MtAdapter pad(encoder.sink());
    Gxtp7863Report r{};
    r.count=1;
    r.contacts[0]={0,true,true,1500,1200};
    assert(pad.update(r,1000));
    r.count=0;
    assert(!pad.update(r,81000) && sink.capture.needsTail);
    assert(pad.release() && !sink.capture.needsTail);
    assert(sink.capture.frames==2 && sink.capture.tails==1);
    assert(pad.release() && sink.capture.tails==1);
}

static void typingRecovery() {
    for (int kind=0;kind<4;++kind) {
        Replay r;
        Typing keys;
        r.pad.bindTyping(keys);
        keys.press(r.ms*1000);
        for (int i=0;i<31;++i,r.ms+=8) r.sample(1,8+i%4,1100+i*15);
        r.sample(0);
        assert(r.pad.typingOnlyFrames==31 && !r.events.down[1] && !r.events.down[2] &&
               !r.events.drags && !r.events.mask && !r.events.moves);
        r.ms+=2; // first new contact exactly 250 ms after make
        if (kind<2) {
            for (int i=0;i<=kind;++i) r.tap(1,80);
            assert(r.events.down[1]==unsigned(kind+1) && r.events.up==unsigned(kind+1));
        } else {
            for (int i=0;i<36;++i,r.ms+=8)
                r.sample(2,1800,kind==2 ? 1100+i*25 : 1100,false,kind==2 ? 280 : 280+i*26);
            r.sample(0);
            assert(kind==2 ? r.events.scroll[1] : r.events.pinch);
        }
    }
    Replay r;
    Typing keys;
    r.pad.bindTyping(keys);
    keys.press(r.ms*1000);
    r.sample(1,5);
    r.ms+=251;
    r.sample(1,6);
    r.ms+=8;
    r.sample(0);
    assert(!r.events.up && !r.events.moves && !r.outOfRange);
    for (int i=0;i<50;++i,r.ms+=8) r.sample(1,800+i*30);
    assert(r.events.moves && r.pad.release() && r.outOfRange==1 && !r.events.mask);
    r.ms+=8;
    r.tap(1,80);
    assert(r.events.down[1]==1 && r.events.up==1 && r.outOfRange==2);
    std::puts("PASS 25G342 typing edge 0 clicks/drags, 250 ms tap/double/scroll/pinch 4/4, held path sleep tail + first tap 1/1");
}

static void gestureMatrix() {
    typingRecovery();
    tailRetry();
    for (bool old:{true,false}) {
        Replay r;
        r.omitTail=old;
        for (int i=0;i<30;i++,r.ms+=8) r.sample(1,800+i*36);
        r.sample(0);
        assert(r.events.moves && !r.events.up);
        r.ms+=800;
        for (int duration:{30,80,150}) r.tap(1,duration);
        assert(r.events.down[1]==(old ? 0u : 3u) && r.events.up==r.events.down[1]);
        assert(r.outOfRange==(old ? 0u : 4u));
        std::printf("PASS %s after tracking: %u/3 taps, %u OutOfRange\n",
                    old?"Boot #6":"with empty tail",r.events.up,r.outOfRange);
    }
    for (bool old:{true,false}) {
        Replay r;
        r.omitTail=old;
        for (int i=0;i<4;i++) {
            if (i==2) r.ms+=712; // also reuse after an 800 ms gap
            r.tap(1,80);
            assert(r.outOfRange==(old ? 0u : unsigned(i+1)));
            assert(r.events.down[1]==(old ? 1u : unsigned(i+1)));
            assert(r.events.up==r.events.down[1]);
        }
        std::printf("PASS %s reused ID: %u/4 taps\n",old?"Boot #6":"with empty tail",r.events.up);
    }
    {
        Replay r;
        for (int duration:{30,80,150}) {
            r.tap(1,duration);
            assert(r.events.up==r.tails && r.events.down[1]==r.tails);
        }
        r.tap(2,80);
        r.tap(2,80);
        assert(r.events.smart && !r.events.down[2]);
    }
    {
        Replay r(Replay::noClick);
        r.tap(1,80);
        assert(!r.events.up);
    }
    {
        Replay r(Replay::secondary);
        r.tap(2,80);
        r.finishTimer();
        assert(r.events.down[2]==1 && r.events.up==1);
    }
    std::puts("PASS 30/80/150 ms, double tap, Smart Zoom, secondary tap and Clicking off");
    {
        Replay r;
        Typing typing;
        r.pad.bindTyping(typing);
        typing.press(r.ms*1000);
        r.sample(1);
        assert(r.pad.typingOnlyFrames==1);
        r.ms+=250;
        r.tap(1,80);
        assert(r.events.up==1);
        r.sample(1,1800,1100,true);
        assert(r.events.mask==1 && r.pad.release() && !r.events.mask);
        r.ms+=3000;
        r.tap(1,80);
        assert(r.events.down[1]==3 && r.events.up==3);
    }
    for (int mode=0;mode<5;mode++) {
        Replay r(mode==1 ? Replay::secondary : mode==4 ? Replay::rightCorner : Replay::boot);
        for (int i=0;i<36;i++,r.ms+=8)
            r.sample(mode==1 ? 2 : 1,mode==0 ? 1800+i*32 : mode==1 ? 1800 : mode==2 ? 100 : 3580,
                     mode>=2 ? 2120 : 1100,i>=5 && i<30);
        r.sample(0);
        assert(r.events.down[mode==0 || mode==3 ? 1 : 2]==1 && r.events.up==1);
        if (!mode) assert(r.events.drags);
    }
    std::puts("PASS ID2 physical drag, two fingers, corner masks 1 left / 2 right");
    for (auto profile:{Replay::tapDrag,Replay::threeDrag}) {
        Replay r(profile);
        if (profile==Replay::tapDrag) r.tap(1,80);
        for (int i=0;i<36;i++,r.ms+=8)
            r.sample(profile==Replay::tapDrag ? 1 : 3,1800+i*32);
        r.sample(0);
        r.finishTimer();
        assert(r.events.drags && r.events.up==1);
    }
    for (int step:{8,36,64}) {
        Replay r;
        int first=-1;
        for (int i=0;i<30;i++,r.ms+=8) {
            r.sample(1,800+i*step);
            if (first<0 && r.events.moves) first=i;
        }
        assert(first>0 && first<=(step==8 ? 7 : 2));
        unsigned before=r.events.moves;
        r.sample(1,800+29*step);
        assert(r.events.moves==before);
        r.ms+=500;
        for (int i=30;i<40;i++,r.ms+=8) r.sample(1,800+i*step);
        assert(r.events.moves>before && !r.pad.timeoutReleases);
        r.sample(0);
        std::printf("PASS step %d first pointer delta at sample %d, stop + 500 ms resume\n",step,first);
    }
    for (int axis:{0,1}) {
        Replay r;
        for (int i=0;i<36;i++,r.ms+=8)
            r.sample(2,1800+(axis ? 0 : i*32),1100+(axis ? i*25 : 0));
        r.sample(0);
        auto before=r.events.scroll[axis];
        CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.12,false);
        assert(before && r.events.scroll[axis]>before);
    }
    for (int n:{2,4,5}) for (int direction:{-1,1}) {
        Replay r;
        for (int i=0;i<36;i++,r.ms+=8) {
            int j=direction<0 ? i : 35-i;
            if (n==2) r.sample(n,1800,1100,false,280+(35-j)*26);
            else r.sample(n,1800,1100,false,380-j*9,650-j*16);
        }
        r.sample(0);
        assert(n==2 ? r.events.pinch : r.events.dock[3]);
    }
    {
        Replay r;
        for (int i=0;i<36;i++,r.ms+=8) r.sample(2,1800,1100,false,280,i*22);
        r.sample(0);
        assert(r.events.rotate);
    }
    for (int n:{3,4}) for (int axis:{0,1}) for (int sign:{-1,1}) {
        Replay r(n==3 && axis ? Replay::vertical : Replay::boot);
        for (int i=0;i<36;i++,r.ms+=8)
            r.sample(n,1800+(axis ? 0 : sign*i*26),1100+(axis ? sign*i*25 : 0));
        r.sample(0);
        assert(r.events.dock[axis+1]);
    }
    std::puts("PASS tap/three-finger drag, XY scroll + timed momentum, pinch, rotate, dock XY and 4/5 pinch/open");
}
