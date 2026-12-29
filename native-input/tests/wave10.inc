// SPDX-License-Identifier: MIT
#include "../core/TouchpadPower.hpp"
#include "../core/Digitizer.hpp"

struct Community {
    unsigned pad=0x40000000, status=1, enable=1, waits=0;
    bool glitch=false, locked=false, low=true;
    static constexpr unsigned bit=1u<<9; // fixture, not inferred from ACPI pin
    Community73 hooks() {
        return {{this,[](void *p,unsigned r) {
            auto &g=*static_cast<Community *>(p);
            assert(r==16 || r==20 || r==24);
            return r==16 ? g.pad : r==20 ? g.status : g.enable;
        },[](void *p,unsigned r,unsigned v) {
            auto &g=*static_cast<Community *>(p);
            if (r==16) {
                if (!g.locked) g.pad=v;
            } else if (r==20) {
                assert(v==bit);
                g.status&=~v;
            } else {
                assert(r==24 && (v&1));
                g.enable=v;
            }
        },[](void *p) {
            auto &g=*static_cast<Community *>(p);
            ++g.waits;
            if (g.glitch) g.low=false;
        }},73,8,16,20,24,9,true,true,[](void *p) { return static_cast<Community *>(p)->low; }};
    }
};

struct Recorder {
    std::vector<Collection> frames;
    bool fail=false;
    EventSink sink() {
        return {this,[](void *p,const Collection &f) {
            auto &r=*static_cast<Recorder *>(p);
            if (r.fail) return false;
            r.frames.push_back(f);
            return true;
        }};
    }
};

struct Events {
    struct Node {
        unsigned index, buttons;
        bool range;
        int x,y,collection,touch,changes;
    } nodes[11]{};
    unsigned made=0, dropped=0, appended=0, dispatched=0, failAt=12;
    Node *create(uint64_t t,unsigned id,unsigned type,bool range,unsigned buttons,int x,int y) {
        assert(t==123 && type==2 && made<11);
        if (made==failAt) return nullptr;
        nodes[made]={id,buttons,range,x,y,0,0,0};
        return &nodes[made++];
    }
    void field(Node *n,unsigned k,int v) {
        if (k==0xb0016) n->collection=v;
        else if (k==0xb0009) n->touch=v;
        else { assert(k==0xb0007); n->changes=v; }
    }
    void append(Node *root,Node *child) {
        assert(root==nodes && child==nodes+appended+1);
        ++appended;
    }
    void drop(Node *) { ++dropped; }
    void dispatch(Node *root) { assert(root==nodes); ++dispatched; }
};

static void multitouch() {
    Recorder log;
    MtAdapter mt(log.sink());
    Gxtp7863Report r{};
    uint64_t t=0;
    auto update=[&](bool expected=true) {
        const bool accepted=mt.update(r,++t);
        assert(accepted==expected);
    };
    for (unsigned n=1; n<=5; ++n) {
        auto b=packet(n);
        assert(r.decode(b.data()+2,30));
        r.scan=65535;
        r.contacts[0].x=921;
        r.contacts[0].y=544;
        r.click=true;
        update();
        auto f=log.frames.back();
        assert(f.count==n && f.touch && f.button && f.scan==65535);
        for (unsigned i=0; i<=n+1; ++i) {
            Events api;
            api.failAt=i;
            assert(dispatchCollection(api,f,123)==(i==n+1));
            assert(api.dropped==api.made && api.dispatched==(i==n+1));
            if (api.dispatched) {
                assert(api.appended==n && api.nodes[0].collection && api.nodes[0].buttons);
                assert(api.nodes[1].index==1 && api.nodes[1].touch && api.nodes[1].changes==7);
                assert(api.nodes[1].x==16384 && api.nodes[1].y==16384);
            }
        }
        r.scan=0;
        for (unsigned j=0; j<n; ++j) {
            r.contacts[j].x=1842;
            r.contacts[j].y=1088;
        }
        update();
        f=log.frames.back();
        assert(f.x==32768 && f.y==32768 && f.changes==4);
        for (unsigned j=0; j<n; ++j) assert(f.children[j].changes==4);
        r.scan=65534;
        update(false);
        r.scan=1;
        r.click=false;
        r.contacts[0].confident=false;
        update();
        f=log.frames.back();
        assert(!f.button && !f.children[n-1].touch && f.children[n-1].index==1);
        assert(mt.release());
    }
    auto tap=packet(1);
    assert(r.decode(tap.data()+2,30));
    update();
    tap[3]=1;
    assert(r.decode(tap.data()+2,30));
    update();
    assert(!log.frames.back().touch && log.frames.back().children[0].changes==3);
    auto five=packet(5);
    assert(r.decode(five.data()+2,30));
    update();
    for (auto &c:r.contacts) c.id+=10;
    update();
    assert(log.frames.back().count==10);
    r.contacts[0].id=16;
    assert(!mt.update(r,t+1));
    assert(mt.expire(t+2499999) && log.frames.back().touch);
    log.fail=true;
    assert(!mt.expire(t+2500000));
    log.fail=false;
    assert(mt.expire(t+2500001) && !log.frames.back().touch);
    assert(log.frames.back().count==5 && mt.timeoutReleases==1);
}

struct Rig {
    Community g;
    Sim s;
    Recorder log;
    GpioInt73 gpio{g.hooks()};
    LpssI2C bus{s.hooks()};
    HidOverI2C pad{bus};
    MtAdapter mt{log.sink()};
    TouchpadPower pm{gpio,pad,mt};
    bool irq(uint64_t t) {
        g.status|=Community::bit;
        return pm.interrupt(8,t);
    }
    bool wake(uint64_t t) {
        s.feed(hid);
        s.feed(Bytes(32));
        s.feed(Bytes(descriptor,descriptor+665));
        return pm.setPowerState(true,t) && irq(t+1);
    }
};

static void powerCycles() {
    using State=TouchpadPower::State;
    Community g;
    auto invalid=g.hooks();
    invalid.pin=72;
    assert(!GpioInt73(invalid).prepare());
    invalid=g.hooks();
    invalid.hostOwned=false;
    assert(!GpioInt73(invalid).prepare());
    g.locked=true;
    GpioInt73 pin(g.hooks());
    assert(!pin.prepare());
    g.locked=false;
    assert(pin.prepare());
    pin.arm();
    g.status|=g.bit;
    assert(pin.claim(8) && g.enable==1 && g.status==(1|g.bit));
    g.status|=g.bit;
    assert(!pin.claim(8));
    assert(pin.arm() && g.status==1);
    g.status|=g.bit;
    assert(pin.claim(8));
    pin.quiet();

    Rig r;
    for (unsigned cycle=0; cycle<100; ++cycle) {
        uint64_t t=cycle*2000000ull;
        r.g.pad=0x40000000;
        assert(r.wake(t) && r.pm.state()==State::streaming);
        assert(r.g.pad==0x40800100 && r.g.status==1 && r.g.enable==(1|g.bit));
        assert(r.s.regs[7]==100 && r.s.regs[8]==200);
        assert(!r.pm.interrupt(8,t+2));
        r.g.status|=g.bit;
        assert(!r.pm.interrupt(7,t+2));
        r.g.glitch=true;
        assert(!r.irq(t+2));
        r.g.glitch=false;
        r.g.low=true;
        r.s.feed(packet(5));
        assert(r.irq(t+3) && r.log.frames.back().touch);
        auto bad=packet(2);
        bad[30]=6;
        r.s.feed(bad);
        assert(!r.irq(t+4) && !r.log.frames.back().touch);
        r.s.feed(packet(1));
        assert(r.irq(t+5));
        assert(r.pm.timer(t+100005) && r.log.frames.back().touch);
        r.s.feed(packet(3));
        assert(r.irq(t+100006));
        assert(r.pm.setPowerState(false,t+100007) && r.pm.state()==State::off);
        assert(r.s.writes.back()==Bytes({5,0,1,8}) && !r.s.regs[0x9c/4]);
        assert(r.g.enable==1 && !r.log.frames.back().touch && !r.irq(t+100008));
    }
    Rig timeout;
    timeout.s.feed(hid);
    assert(timeout.pm.setPowerState(true,0));
    timeout.pm.resetIssued(61000);
    assert(timeout.pm.timer(5060999) && !timeout.pm.timer(5061000));
    assert(timeout.pm.state()==State::fault && timeout.wake(6000000));
    Rig cancel;
    cancel.s.feed(hid);
    assert(cancel.pm.setPowerState(true,0) && cancel.pm.setPowerState(false,1));
    assert(cancel.s.writes.back()==Bytes({5,0,1,8}));
    for (unsigned at:{1,33,37,41,73,740,751,762,794}) {
        Rig broken;
        broken.s.abortAt=at;
        if (at==41 || at==33) broken.s.reason=4096;
        bool ok=broken.wake(0);
        broken.s.feed(packet(2));
        assert(!(ok && broken.irq(2) && broken.pm.setPowerState(false,3)));
        assert(broken.pm.state()==State::fault && broken.g.enable==1 &&
               !broken.s.regs[0x9c/4]);
    }
    std::puts("PASS digitizer 0-5 contacts, GPIO73, 100 sleep cycles, 9 PM abort sites");
}
