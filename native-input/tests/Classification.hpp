// SPDX-License-Identifier: MIT
#pragma once
#include "Parser.hpp"

// 25G342 x86_64 only. Leaf predicates operate on the two inline MTContacts
// and resting flag. No manager, device, callback or IOHIDEvent is created.
static uint8_t *plugin() {
    void *lib=dlopen("/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library/Extensions/"
                     "AppleMultitouchDriver.kext/Contents/PlugIns/MultitouchHID.plugin/"
                     "Contents/MacOS/MultitouchHID",RTLD_LOCAL|RTLD_NOW);
    assert(lib);
    const uint8_t uuid[]={0x55,0x83,0x54,0xfc,0xab,0xad,0x33,0x5c,
                          0xa0,0x92,0xb3,0x3e,0x98,0x5f,0x12,0x01};
    return imageBase(dlsym(lib,"_ZNK12MTParserPath15isFingerContactEv"),0xd518,uuid);
}

static void checkFinger(const uint8_t *contact) {
    static auto finger=reinterpret_cast<bool (*)(const void *)>(plugin()+0xd518);
    alignas(16) uint8_t path[0x258]{};
    memcpy(path+0x18,contact,96);
    assert(finger(path));
}

static void classification() {
    auto *mt=framework(), *hid=plugin();
    using Predicate=bool (*)(const void *);
    auto active=reinterpret_cast<Predicate>(mt+0x13184);
    auto finger=reinterpret_cast<Predicate>(hid+0xd518);
    auto eligible=reinterpret_cast<Predicate>(hid+0xd494);
    auto unidentified=reinterpret_cast<Predicate>(hid+0xd606);
    auto click=reinterpret_cast<Predicate>(hid+0xd68a);
    auto palm=reinterpret_cast<Predicate>(hid+0xd548);
    auto thumb=reinterpret_cast<Predicate>(hid+0xd4f8);
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter adapter(encoder.sink());
    Gxtp7863Report r{};
    r.count=1;
    r.contacts[0]={0,true,true,900,900};
    using Init=void (*)(void *,int);
    using Tap=bool (*)(const void *,const void *,const void *,bool);
    auto init=reinterpret_cast<Init>(hid+0x34728);
    auto tap=reinterpret_cast<Tap>(hid+0x38e06);
    alignas(16) uint8_t cycle[0x500]{}, hand[0x200]{}, still[0x200]{};
    init(cycle+0x170,1000);
    float threshold;
    memcpy(&threshold,cycle+0x170,4);
    assert(threshold==0.6f);
    int lastX=0;
    for (unsigned stage=3;stage<=5;++stage) {
        r.scan+=80;
        r.contacts[0].x+=100;
        if (stage==5) r.count=0;
        assert(adapter.update(r,r.scan*100ull));
        auto frame=log.last;
        assert(frame.bytes[16]==1 && frame.bytes[23]==stage && frame.bytes[24]==2);
        int x=int16_t(le16(frame.bytes+26));
        assert(int16_t(le16(frame.bytes+30))==(stage==4 ? (x-lastX)*10 : 0));
        lastX=x;
        // First replay the unmodified encoder output, then the old wire
        // format and single-variable controls around both thresholds.
        for (int variant=-2;variant<=13;++variant) {
            frame=log.last;
            if (variant==-1) {
                frame.bytes[24]=0;
                memset(frame.bytes+30,0,14);
            } else if (variant>=12) frame.bytes[42]=stage==5 ? 0 : uint8_t(141+variant);
            else if (variant>=0) frame.bytes[24]=uint8_t(variant);
            const auto identity=frame.bytes[24];
            alignas(16) uint8_t device[8192]{}, rep[4096]{}, paths[2][0x258]{};
            device[0x64]=1;
            using Parse=bool (*)(const uint8_t *,int,void *,void *);
            assert(reinterpret_cast<Parse>(mt+0x1122f)(frame.bytes,frame.size,rep,device));
            const int16_t edges[]={7869,-7356,9956,-174};
            auto *path=paths[1], *contact=path+0x18;
            using Convert=void (*)(const int16_t *,void *,const void *,uint64_t,unsigned,double);
            reinterpret_cast<Convert>(mt+0x16ed0)(edges,contact,rep+0x74,123,0,0.5);
            assert(active(contact) && read32(contact+0x18)==identity);
            assert(!read32(contact+0x1c));
            float size;
            memcpy(&size,contact+0x30,4);
            assert(size==(stage!=5 && variant!=-1 ? 1.f : 0.f));
            // A one-contact peak (0x52a0 -> 0x4db3). Hold timing and
            // displacement fixed to isolate the strength predicate.
            memcpy(hand+0xcc,contact+0x5c,4);
            assert(tap(cycle,hand,still,true)==(stage!=5 && variant!=-1 && variant!=12));
            const bool valid=identity>=1 && identity<=5;
            assert(finger(path)==valid && eligible(path)==valid);
            assert(unidentified(path)==!identity && palm(path)==(identity>=6));
            assert(thumb(path)==(identity==1) && click(path)==(valid && stage!=5));
            // Isolate translation selection with a known post-filter delta.
            alignas(16) uint8_t motion[0x200]{}, states[0x200]{};
            auto *start=paths[0];
            memcpy(states+0x118,&start,sizeof start);
            motion[0xc]=1;
            const float dx=4.f, speed=1.f;
            memcpy(path+0x1c0,&dx,4);
            memcpy(path+0x218,&speed,4);
            using Extract=void (*)(void *,const void *);
            reinterpret_cast<Extract>(hid+0x360e)(motion,states);
            float out;
            memcpy(&out,motion+0xc0,4);
            assert(out==(valid && stage!=5 ? dx : 0.f));
            path[0x245]=1;
            assert(!finger(path) && eligible(path)==valid);
        }
    }
    std::puts("PASS 25G342 MultitouchHID identities 0..11, stages 3..5, resting, click source, translation, tap 0/153/154/192");
}

// Exercise the actual screen filter before translation. Inputs outside the
// report are controlled fixtures, including the candidate path and geometry.
static float filteredStroke(unsigned step=36,unsigned axis=0,unsigned fingers=1,bool controls=true) {
    auto *mt=framework(), *hid=plugin();
    using Init=void (*)(void *,int,int,bool,const void *,unsigned);
    using Construct=void (*)(void *,int,int,void *);
    using Update=void (*)(void *,void *,double,const void *,const void *);
    using Filter=void (*)(void *,const void *,const void *,const void *,const void *);
    using Mask=unsigned (*)(void *);
    using Extract=void (*)(void *,const void *);
    using Destroy=void (*)(void *);
    using Parse=bool (*)(const uint8_t *,int,void *,void *);
    using Convert=void (*)(const int16_t *,void *,const void *,uint64_t,unsigned,double);
    const int16_t edges[]={7869,-7356,9956,-174};
    // MTSurfaceDimensions +0x08 origin, +0x10 mm, +0x18 test pixels.
    alignas(16) float surface[16]={0,0,0,0,117,69,1170,690};
    alignas(16) uint8_t params[256]{}, zones[256]{}, tip[256]{};
    reinterpret_cast<Init>(hid+0x34326)(params,1000,0x27,false,surface,5);
    enum Stroke { legacy, noIdentity, noSize, noVelocity, current };
    const char *names[]={"legacy","no identity","no size","no velocity","current"};
    float result=0;
    for (int variant=controls ? legacy : current;variant<=current;++variant) {
        Capture log;
        Mt2Encoder encoder({&log,Capture::emit});
        MtAdapter pad(encoder.sink());
        Gxtp7863Report r{};
        r.count=fingers;
        r.contacts[0]={0,true,true,800,400};
        r.contacts[1]={1,true,true,1600,400};
        alignas(16) uint8_t paths[3][0x258]{}, states[0x300]{}, motion[0x200]{};
        auto *start=paths[0];
        auto *dimensions=surface;
        memcpy(states+0x118,&start,sizeof start);
        memcpy(states+0x28,&dimensions,sizeof dimensions);
        for (unsigned j=1;j<=fingers;++j) {
            motion[8+4*j]=uint8_t(j);
            reinterpret_cast<Construct>(hid+0xc8d8)(paths[j],1000,0x27,nullptr);
        }
        float total=0;
        unsigned moved=0, translated=0;
        for (unsigned i=0;i<=24;++i) {
            if (!i) r.scan=10000;
            else if (i!=12) r.scan+=80; // repeated scan during motion
            if (i<24) for (unsigned j=0;j<fingers;++j) {
                auto &c=r.contacts[j];
                (axis ? c.y : c.x)+=step;
            }
            assert(pad.update(r,1000000+i*8000ull));
            auto frame=log.last;
            if (variant==legacy) {
                frame.bytes[24]=0;
                memset(frame.bytes+30,0,14);
            } else if (variant==noIdentity) frame.bytes[24]=0;
            else if (variant==noSize) memset(frame.bytes+40,0,2);
            else if (variant==noVelocity) memset(frame.bytes+30,0,4);
            alignas(16) uint8_t device[8192]{}, rep[4096]{}, contact[96]{};
            device[0x64]=1;
            assert(reinterpret_cast<Parse>(mt+0x1122f)(frame.bytes,frame.size,rep,device));
            double time=read32(rep)/1000.;
            memcpy(states+16,states+8,8);
            memcpy(states+8,&time,8);
            for (unsigned j=1;j<=fingers;++j) {
                auto *path=paths[j];
                reinterpret_cast<Convert>(mt+0x16ed0)(edges,contact,rep+0x74+30*(j-1),i,0,time);
                reinterpret_cast<Update>(hid+0xcbb4)(path,contact,time,surface,zones);
                reinterpret_cast<Filter>(hid+0xf2ac)(path,states,surface,params,tip);
                auto mask=reinterpret_cast<Mask>(hid+0xd82a)(path);
                if (!i) assert((mask&3)==(variant==legacy || variant==noSize ? 2u : 3u));
                if (i<24) moved+=bool(mask&4);
                if (variant==current && i && i<24) {
                    float v;
                    memcpy(&v,contact+0x28+axis*4,4);
                    float expected=step*125.f/(axis ? -2176 : 3684);
                    assert(v/expected>0.96f && v/expected<1.04f);
                }
            }
            reinterpret_cast<Extract>(hid+0x360e)(motion,states);
            float dx;
            memcpy(&dx,motion+0xc0+4*axis,4);
            if (variant==current) {
                // Default screen hysteresis absorbs the beginning of a slow
                // stroke. Once moving, even the duplicate scan must translate.
                if (!i || i==24) assert(dx==0);
                else {
                    if (translated || step>=36 || i>=6) assert(dx>0);
                    translated+=dx>0;
                }
            }
            total+=dx;
        }
        for (unsigned j=1;j<=fingers;++j) reinterpret_cast<Destroy>(hid+0xcb28)(paths[j]);
        if (variant==legacy || variant==noIdentity || variant==noVelocity) assert(total==0);
        if (variant==noIdentity) assert(moved==23);
        if (variant==noVelocity) assert(!moved);
        if (variant==current) {
            assert(total>0 && translated==(step==8 ? 18u : 23u));
            result=total;
        }
        std::printf("PASS %u-finger %c step %u %s, %u move masks, delta %.2f\n",
                    fingers,axis ? 'Y' : 'X',step,names[variant],moved,total);
    }
    return result;
}
