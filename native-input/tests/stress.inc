// SPDX-License-Identifier: MIT
#include "../core/HidOverI2C.hpp"

static void palms() {
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter adapter(encoder.sink());
    Gxtp7863Report r{};
    r.count=2;
    r.contacts[0]={1,true,true,10,1000};
    r.contacts[1]={2,true,true,1842,1088,300};
    auto send=[&](unsigned n) {
        ++r.scan;
        assert(adapter.update(r,r.scan*1000ull) && log.last.bytes[16]==n);
    };
    for (unsigned i=0;i<50;i++) {
        r.contacts[0].x=10+i%8;
        send(1);
        assert(log.last.bytes[23]==(i ? 4 : 3));
    }
    r.contacts[0].x=45;
    r.contacts[1].areaMm2=299;
    send(2);
    assert(log.last.bytes[23]==4 && log.last.bytes[45]==3);
    r.contacts[0].x=0;
    r.contacts[1].areaMm2=400;
    send(2);
    assert(log.last.bytes[23]==4 && log.last.bytes[45]==5);
    r.contacts[0].confident=false;
    r.click=true;
    send(1);
    assert(log.last.bytes[23]==5 && log.last.mouse[1]);
    r.contacts[0].confident=true;
    r.click=false;
    send(1);
    assert(log.last.bytes[23]==3 && !log.last.mouse[1]);
}

static void stress() {
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter adapter(encoder.sink());
    if (plugin()) log.checkContact=checkFinger;
    uint8_t labels[16]{};
    unsigned seed=0x7863;
    auto random=[&] { seed=1664525u*seed+1013904223u; return seed; };
    auto put=[](uint8_t *p,unsigned v) {p[0]=uint8_t(v);p[1]=uint8_t(v>>8);};
    auto decode=[](Gxtp7863Report &r,const uint8_t *p,size_t size) {
        size_t n=0;
        return HidOverI2C::frame(p,size,n) && r.decode(p+2,n);
    };
    struct Point {bool down; int x,y;};
    Point prior[16]{};
    bool button=false;
    Gxtp7863Report r{};
    unsigned paths=0;
    for (unsigned k=0;k<12000;k++) {
        // 60-frame strokes: move, scroll, pinch, drag, swipe, staggered five.
        const unsigned kind=(k/60)%6, step=k%60;
        constexpr unsigned fingers[]={1,2,2,3,4,5};
        unsigned n=step==59 ? 0 : fingers[kind];
        if (kind==5 && step<5) n=step+1;
        if (kind==5 && step>=55) n=59-step;
        const bool click=(kind==0 || kind==3) && step>=8 && step<50;
        uint8_t b[32]={32,0,4};
        b[30]=uint8_t(n);
        b[31]=click;
        put(b+28,65500+k*80);
        Point expected[16]{};
        const unsigned rotation=random()%5;
        for (unsigned j=0;j<n;j++) {
            unsigned i=(j+rotation)%n;
            unsigned id=(i+11+(kind==5 && step>=30 ? 5 : 0))%16;
            unsigned x=800+420*i, y=900;
            if (kind==1) y+=step*10;
            else if (kind==2) x=i ? 2100+step*8 : 1500-step*8;
            else x+=step*9;
            if (kind==5) y+=random()%50;
            auto *slot=b+3+5*j;
            slot[0]=uint8_t(id*16+3);
            put(slot+1,x);
            put(slot+3,y);
            auto fixed=[](unsigned v,unsigned max){return int(double(v)*65536/max+0.5);};
            expected[id]={true,-7356+int(fixed(x,3684)*15225./65536+0.5),
                          -174+int((65536-fixed(y,2176))*10130./65536+0.5)};
        }
        assert(decode(r,b,sizeof b) && adapter.update(r,1+8000ull*k));
        auto &f=log.last;
        assert(f.mouse[1]==click && f.buttonChanged==(click!=button));
        button=click;
        assert(read32(f.bytes+4)==6550+8*k);
        unsigned used=0;
        bool seen[16]{};
        for (unsigned i=0;i<f.bytes[16];i++) {
            auto *p=f.bytes+22+22*i;
            const unsigned id=p[0]-1u;
            assert(id<16 && !seen[id]);
            seen[id]=true;
            auto pos=expected[id].down ? expected[id] : prior[id];
            assert(pos.down && p[1]==(expected[id].down ? prior[id].down ? 4 : 3 : 5));
            assert(int16_t(le16(p+4))==pos.x && int16_t(le16(p+6))==pos.y);
            if (prior[id].down) assert(labels[id]==p[2]);
            if (expected[id].down) {
                assert(!(used&(1u<<p[2])));
                used|=1u<<p[2];
                labels[id]=p[2];
            }
            ++paths;
        }
        for (unsigned i=0;i<16;i++) {
            assert(seen[i]==(expected[i].down || prior[i].down));
            prior[i]=expected[i];
        }
        // Invalid I2C input stops at the framing/descriptor boundary.
        size_t size=32;
        switch (k%6) {
        case 0: size=random()%32; break;
        case 1: b[30]=1; put(b+4,3685+random()%60000); break;
        case 2: memset(b,0,sizeof b); break;
        case 3: b[30]=uint8_t(6+random()%250); break;
        case 4: b[30]=2; b[8]=b[3]=3; break;
        default: b[random()%32]^=uint8_t(random()); b[31]|=2; break;
        }
        auto before=r;
        assert(!decode(r,b,size) && r.scan==before.scan && r.active==before.active &&
               r.count==before.count && r.click==before.click && log.frames==k+1);
    }
    std::printf("PASS Apple MT2 + ID2 12000/12000 frames, %u paths%s, 12000 malformed rejected\n",
                paths,log.checkContact ? " passed MultitouchHID isFingerContact" : "");
}

#include "../keyboard/Set1.hpp"

static void typingStress() {
    Typing clock;
    Set1 keys({&clock,[](void *,const uint8_t *,unsigned){return true;},
               [](void *p,uint64_t t){static_cast<Typing *>(p)->press(t);}});
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter pad(encoder.sink());
    pad.bindTyping(clock);
    for (unsigned i=0;i<200;i++) {
        uint64_t t=1000000ull*(i+1);
        Gxtp7863Report r{};
        auto send=[&](unsigned offset,unsigned count) {
            r.scan=uint16_t(log.frames);
            assert(pad.update(r,t+offset));
            assert(log.last.bytes[16]==count && log.last.mouse[1]==r.click);
        };
        assert(keys.byte(0x2a,t));
        r.count=2;
        r.contacts[0]={0,true,true,1000,900};
        r.contacts[1]={1,true,true,2000,900};
        send(1,2);
        assert(keys.byte(0x1e,t+2));
        r.count=5;
        for (unsigned j=2;j<5;j++) r.contacts[j]={uint8_t(j),true,true,1500,1000};
        r.contacts[2].x=5;
        for (unsigned j=0;j<25;j++) {
            r.click=j>=3 && j<15;
            r.contacts[0].x+=10;
            r.contacts[1].x+=10;
            r.contacts[2].x+=10;
            send(10000*j+3,2);
            auto *p=log.last.bytes+22;
            assert(p[0]==1 && p[1]==4 && p[22]==2 && p[23]==4);
            assert(log.last.buttonChanged==(j==3 || j==15));
        }
        assert(keys.byte(0x9e,t+245000) && keys.byte(0xaa,t+245001));
        send(250001,2);
        send(250002,5);
        for (unsigned j=2;j<5;j++) assert(log.last.bytes[23+22*j]==3);
        assert(keys.byte(0x30,t+250003));
        r.count=0;
        r.click=true;
        send(250004,5);
        for (unsigned j=0;j<5;j++) assert(log.last.bytes[23+22*j]==5);
        r.click=false;
        send(250005,0);
        assert(keys.releaseAllKeys());
    }
    assert(log.frames==6000);
    std::puts("PASS Apple MT2 typing + ID2 6000/6000 frames, 250ms boundary, active drag, lifts");
}
