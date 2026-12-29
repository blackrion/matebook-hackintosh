// SPDX-License-Identifier: MIT
#include "Classification.hpp"
#include "stress.inc"
#include "Gestures.hpp"

int main() {
    setbuf(stdout,nullptr);
    classification();
    holdAndClock();
    if (plugin()) {
        gestureMatrix();
        for (unsigned step:{8,36,64}) {
            float x=filteredStroke(step,0,1,step==36);
            float y=filteredStroke(step,1,1,false);
            assert(y/x>0.97f && y/x<1.03f);
            float scroll=filteredStroke(step,1,2,false);
            assert(scroll/y>0.97f && scroll/y<1.03f);
        }
    } else {
        std::fputs("::warning::SKIP mt2 plug-in predicates, gestures and filtering: "
                   "25G342 KDK MultitouchHID.plugin missing. MT2 parser and wire tests still run.\n",stderr);
    }
    palms();
    typingStress();
    stress();
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter adapter(encoder.sink());
    Gxtp7863Report r{};
    r.scan=65530;
    assert(adapter.update(r,1));
    auto &frame=log.last;
    auto *h=frame.bytes;
    assert(frame.size==22 && read32(h+4)==6553);
    uint64_t now=1;
    auto next=[&] {
        r.scan+=10;
        now+=1000;
        assert(adapter.update(r,now));
    };
    for (unsigned n=1;n<=5;n++) {
        r.count=n;
        for (unsigned i=0;i<n;i++) r.contacts[i]={uint8_t(15-i),true,true,uint16_t(921+i*100),544};
        next();
        if (n==1) assert(read32(h+4)==6554);
        assert(h[16]==n && int16_t(le16(h+26))==-3550 && le16(h+28)==7424);
        for (unsigned i=0;i<n;i++) assert(h[22+22*i]==16-i && h[23+22*i]==3);
        for (unsigned i=0;i<n;i++) {
            r.contacts[i].x+=n==2 ? 0 : 100;
            r.contacts[i].y=n==4 ? 0 : 100;
        }
        next();
        for (unsigned i=0;i<n;i++) {
            const auto *p=h+22+22*i;
            assert(p[1]==4 && (le16(p+6)==9956)==(n==4));
            assert(int16_t(le16(p+4))==-7356+int((((r.contacts[i].x*65536u+1842)/3684)*15225u+32768)/65536));
        }
        r.click=true;
        r.contacts[0].confident=false;
        next();
        assert(frame.buttonChanged && frame.mouse[0]==2 && frame.mouse[1]==1);
        assert(h[16]==n && h[22*n]==16 && h[22*n+1]==5);
        r.click=false;
        r.count=0;
        next();
        assert(frame.buttonChanged && !frame.mouse[1] && h[16]==n-1);
        for (unsigned i=0;i<n-1;i++) assert(h[23+22*i]==5);
        next();
        assert(frame.size==22 && !frame.buttonChanged);
    }
    r.count=5;
    for (unsigned i=0;i<5;i++) r.contacts[i]={uint8_t(i),true,true,1842,1088};
    r.contacts[0].x=65535;
    assert(!adapter.update(r,now));
    r.contacts[0].x=1842;
    next();
    for (auto &c:r.contacts) { c.x=3684; c.y=2176; }
    next();
    assert(le16(h+26)==7869 && int16_t(le16(h+28))==-174);
    for (auto &c:r.contacts) { c.id+=5; c.x=1842; c.y=1088; }
    log.accept=false;
    assert(!adapter.update(r,now));
    log.accept=true;
    next();
    assert(h[16]==10 && frame.size==242);
    for (unsigned i=0;i<10;i++) assert(h[23+22*i]==(i<5 ? 3 : 5));
    assert(adapter.release() && h[16]==5);
    r={};
    next();
    assert(!h[16]);
    r.scan+=320; now+=32000; // catch up after 1 ms samples plus lift tails
    assert(adapter.update(r,now));
    const auto time=read32(h+4);
    now+=uint64_t(0x100000000ULL-time+3)*1000;
    assert(adapter.update(r,now) && read32(h+4)==3);
    for (unsigned i=0;i<256;i++) next();
    uint8_t raw[30]={4,0x13,0x32,0x07,0x40,0x04};
    raw[28]=raw[29]=1;
    assert(r.decode(raw,sizeof raw));
    next();
    assert(h[16]==1 && h[22]==2 && h[23]==3 && frame.mouse[1]);
    assert(le16(h+26)==257 && le16(h+28)==4891);
    raw[1]=0x11;
    raw[29]=0;
    assert(r.decode(raw,sizeof raw));
    next();
    assert(h[23]==5 && frame.buttonChanged && !frame.mouse[1]);
    std::puts("PASS MT2 0-5 paths, click, palm, lifts, retry, scan/time/sequence wrap, 25G342 parser + MTContact");
}
