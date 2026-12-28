// SPDX-License-Identifier: MIT
#include "../core/HidOverI2C.hpp"
#include <cassert>
#include <cstdio>
#include <deque>
#include <vector>

using namespace flmh;
using Bytes=std::vector<uint8_t>;
constexpr uint8_t descriptor[]={
#include "../abi/25G342/descriptor.inc"
};

// Two-entry FIFO, one command consumed every three simulated microseconds.
// Independent register offsets and expected bytes make wire regressions visible.
struct Sim {
    unsigned regs[1024]{}, ticks=0, resets=0, abortAt=0, reason=1, executed=0;
    unsigned period=3, released=0, type=0x44570140;
    bool busy=false, stall=false, stuckEnable=false, dropStop=false;
    std::deque<unsigned> tx, rx;
    std::deque<uint8_t> source;
    std::vector<Bytes> writes;
    Bytes pending;
    size_t reads=0;
    std::vector<size_t> lengths;

    Registers hooks() {
        return {this,
            [](void *p,unsigned r) { return static_cast<Sim*>(p)->read(r); },
            [](void *p,unsigned r,uint32_t v) { static_cast<Sim*>(p)->write(r,v); },
            [](void *p) { static_cast<Sim*>(p)->tick(); }};
    }
    void feed(const Bytes &b) { source.insert(source.end(),b.begin(),b.end()); }
    unsigned read(unsigned r) {
        switch (r) {
        case 0xfc: assert((regs[0x204/4]&3)==3 && ticks-released>=10); return type;
        case 0x10: {
            assert(!rx.empty());
            auto v=rx.front();
            rx.pop_front();
            return v;
        }
        case 0x70:
            return unsigned(busy) | (tx.size()<2?2:0) | (tx.empty()?4:1) | (rx.empty()?0:8);
        case 0x40: regs[0x34/4]=0; return 0;
        case 0x54: regs[0x34/4]&=~64u; regs[0x80/4]=0; return 0;
        case 0x60: regs[0x34/4]&=~512u; return 0;
        default: return regs[r/4];
        }
    }
    void write(unsigned r,unsigned v) {
        if (r==0x204 && (v&3)==3) released=ticks;
        if (r==0x204 && !(v&3)) {
            ++resets;
            tx.clear();
            rx.clear();
            reads=0;
            pending.clear();
            for (auto &value:regs) value=0;
        } else if (r==0x6c) {
            if (!stuckEnable) regs[0x9c/4]=v;
        } else if (r==0x10) {
            assert(!busy && regs[0x9c/4] && tx.size()<2);
            tx.push_back(v);
            return;
        } else if (r!=0x204) {
            assert(!regs[0x9c/4]);
        }
        regs[r/4]=v;
    }
    void tick() {
        if (++ticks%period || stall || tx.empty()) return;
        auto cmd=tx.front();
        tx.pop_front();
        if (++executed==abortAt) {
            regs[0x34/4]|=64;
            regs[0x80/4]=reason;
            return;
        }
        if (cmd&256) {
            assert(bool(cmd&1024)==(!pending.empty() && !reads));
            assert(!source.empty() && rx.size()<2);
            rx.push_back(source.front());
            source.pop_front();
            ++reads;
        } else {
            assert(!(cmd&1024) && !reads);
            pending.push_back(uint8_t(cmd));
        }
        if (cmd&512) {
            if (!dropStop) regs[0x34/4]|=512;
            writes.push_back(pending);
            lengths.push_back(reads);
            reads=0;
            pending.clear();
        }
    }
};

static void controller() {
    Sim s;
    LpssI2C bus(s.hooks());
    uint8_t data[4]={1,2,3,4};
    assert(bus.transfer(data,1,nullptr,0)==Result::offline);
    s.regs[0x204/4]=4;
    assert(bus.configure());
    assert(s.read(0x204)==7 && s.read(0)==0x65 && s.read(4)==93);
    assert(s.read(0x1c)==100 && s.read(0x20)==200 && s.read(0x7c)==65542);
    assert(bus.transfer(nullptr,1,nullptr,0)==Result::invalid);
    assert(bus.transfer(data,33,nullptr,0)==Result::invalid);
    assert(bus.transfer(nullptr,0,data,666)==Result::invalid);
    assert(bus.transfer(nullptr,0,nullptr,0)==Result::invalid);
    s.feed({9,8,7,6});
    assert(bus.transfer(data,4,data,4)==Result::ok);
    assert(s.writes.back()==Bytes({1,2,3,4}) && data[0]==9 && data[3]==6);
    for (unsigned reason:{1,8,4096,64}) {
        s.reason=reason;
        s.abortAt=s.executed+2;
        auto before=s.resets;
        assert(bus.transfer(data,4,nullptr,0)==(reason==4096?Result::arbitration:
                                               reason==64?Result::abort:Result::nack));
        assert(s.resets==before+1 && bus.transfer(data,4,nullptr,0)==Result::ok);
    }
    s.period=50;
    Bytes report(665);
    s.feed(Bytes(descriptor,descriptor+665));
    auto start=s.ticks;
    assert(bus.transfer(data,2,report.data(),665)==Result::ok && s.ticks-start>30000);
    assert(report==Bytes(descriptor,descriptor+665));
    s.period=3;
    s.stall=true;
    assert(bus.transfer(data,4,nullptr,0)==Result::timeout);
    s.stall=false;
    s.dropStop=true;
    assert(bus.transfer(data,4,nullptr,0)==Result::timeout);
    s.dropStop=false;
    assert(bus.transfer(data,4,nullptr,0)==Result::ok);
    s.stuckEnable=true;
    assert(!bus.configure() && bus.transfer(data,1,nullptr,0)==Result::offline);
}

static Bytes packet(unsigned fingers) {
    Bytes b(32);
    b[0]=32;
    b[2]=4;
    for (unsigned i=0; i<fingers; ++i) {
        b[3+i*5]=uint8_t(3+16*i);
        b[4+i*5]=uint8_t(110+i);
        b[6+i*5]=uint8_t(120+i);
    }
    b[30]=uint8_t(fingers);
    return b;
}

static void reports() {
    Gxtp7863Report r{};
    for (unsigned n=0; n<=5; ++n) {
        auto b=packet(n);
        b[28]=b[29]=255;
        b[31]=1;
        assert(r.decode(b.data()+2,30) && r.count==n && r.active==(1u<<n)-1);
        assert(r.click && r.scan==65535);
        for (unsigned i=0; i<n; ++i) {
            b[4+5*i]+=20;
            b[6+5*i]+=30;
        }
        b[28]=b[29]=b[31]=0;
        assert(r.decode(b.data()+2,30) && !r.released && !r.click && !r.scan);
        for (unsigned i=0; i<n; ++i)
            assert(r.contacts[i].x==130+i && r.contacts[i].y==150+i);
        for (unsigned i=0; i<n; ++i) b[3+5*i]&=~2;
        assert(r.decode(b.data()+2,30) && r.released==(1u<<n)-1 && !r.active);
    }
    auto b=packet(2);
    b[3]=0xf3;
    b[4]=100; b[5]=14; b[6]=128; b[7]=8;
    assert(r.decode(b.data()+2,30) && r.active==0x8002);
    b[3]=0xf2;
    assert(r.decode(b.data()+2,30) && r.released==0x8000 && !r.contacts[0].confident);
    for (unsigned i:{2,3,4,6,8,30,31}) {
        auto bad=b;
        bad[i]=i==8?0xf3:255;
        assert(!r.decode(bad.data()+2,30) && r.active==2);
    }
    b.resize(65);
    size_t payload=0;
    for (size_t available=0; available<=65; ++available) {
        for (unsigned length=0; length<=65; ++length) {
            b[0]=uint8_t(length);
            const bool ok=available<=64 && length>=3 && length<=available;
            assert(HidOverI2C::frame(b.data(),available,payload)==ok);
            assert(payload==(ok?length-2:0));
        }
        if (available!=30) assert(!r.decode(b.data()+2,available));
    }
    b[1]=255;
    assert(!HidOverI2C::frame(b.data(),32,payload));
    assert(!HidOverI2C::frame(nullptr,2,payload) && !r.decode(nullptr,30));
}

static const Bytes hid={30,0,0,1,153,2,2,0,3,0,32,0,4,0,0,0,5,0,6,0,
                        198,39,224,1,6,134,0,0,0,0};
static void lifecycle() {
    using State=HidOverI2C::State;
    Sim s;
    LpssI2C bus(s.hooks());
    HidOverI2C pad(bus);
    assert(!pad.interrupt() && !pad.sleep() && !pad.descriptor());
    s.feed(hid);
    assert(pad.wake());
    pad.resetTimedOut();
    assert(pad.state()==State::fault && !pad.interrupt());
    for (int cycle=0; cycle<3; ++cycle) {
        s.writes.clear();
        s.lengths.clear();
        s.feed(hid);
        assert(pad.wake() && pad.state()==State::resetting && !pad.descriptor());
        s.feed(Bytes(32));
        s.feed(Bytes(descriptor,descriptor+665));
        assert(pad.interrupt() && pad.state()==State::streaming && pad.descriptor());
        pad.resetTimedOut();
        assert(pad.state()==State::streaming);
        assert(s.writes==std::vector<Bytes>({{1,0},{5,0,0,8},{5,0,0,1},{},{2,0},
               {5,0,51,3,6,0,5,0,3,3,0},{5,0,53,3,6,0,5,0,5,3,0}}));
        assert(s.lengths==std::vector<size_t>({30,0,0,32,665,0,0}));
        s.feed(packet(5));
        assert(pad.interrupt() && pad.last().active==31);
        auto bad=packet(1);
        bad[0]=31;
        s.feed(bad);
        assert(!pad.interrupt() && pad.last().active==31);
        s.feed(packet(0));
        assert(pad.interrupt() && pad.last().released==31);
        s.feed(packet(3));
        assert(pad.interrupt() && pad.sleep() && pad.state()==State::asleep);
        assert(!pad.last().active && !pad.interrupt() && !pad.descriptor());
        assert(s.writes.back()==Bytes({5,0,1,8}));
    }
    for (unsigned i:{0,1,2,3,4,5,6,8,10,11,16,18,20,21,22,23}) {
        auto bad=hid;
        bad[i]=(i==6 || i==8 || i==16 || i==18) ? 0 : i==10 ? 65 : bad[i]^1;
        s.feed(bad);
        assert(!pad.wake() && pad.state()==State::fault && !pad.diagnostics().valid);
        assert(pad.diagnostics().words[i/2]==le16(&bad[i&~1u]));
    }
    auto variant=hid;
    variant[7]=1; variant[9]=2; variant[10]=64;
    variant[17]=3; variant[19]=4; variant[24]++; variant[29]=255;
    s.writes.clear();
    s.feed(variant);
    auto start=s.ticks;
    assert(pad.wake() && s.ticks-start>=1500 && pad.diagnostics().valid);
    for (unsigned i=0;i<15;++i) assert(pad.diagnostics().words[i]==le16(&variant[2*i]));
    s.abortAt=s.executed+1;
    s.feed(Bytes(64));
    s.feed(Bytes(descriptor,descriptor+665));
    assert(pad.interrupt() && pad.diagnostics().resetDone && bus.abortSource()==1);
    assert(s.writes[1]==Bytes({5,3,0,8}) && s.writes[2]==Bytes({5,3,0,1}));
    assert(s.writes[3].empty() && s.writes[4]==Bytes({2,1}));
    assert(s.writes[5]==Bytes({5,3,51,3,6,4,5,0,3,3,0}));
    auto padded=packet(2);
    padded.resize(64);
    s.feed(padded);
    assert(pad.interrupt() && pad.last().active==3 && s.lengths.back()==64);
    assert(pad.sleep() && s.writes.back()==Bytes({5,3,1,8}));
    s.feed(hid);
    assert(pad.wake());
    s.feed(packet(1));
    assert(!pad.interrupt() && pad.state()==State::fault);
    s.feed(hid);
    assert(pad.wake());
    s.feed(Bytes(32));
    s.feed(Bytes(665));
    assert(!pad.interrupt() && !pad.descriptor());
    // Abort within each phase, including both feature writes and sleep.
    for (unsigned at:{1,33,37,41,73,740,751,762,794}) {
        Sim fault;
        LpssI2C controller(fault.hooks());
        HidOverI2C device(controller);
        fault.abortAt=at;
        if (at==41) fault.reason=4096;
        fault.feed(hid);
        fault.feed(Bytes(32));
        fault.feed(Bytes(descriptor,descriptor+665));
        fault.feed(packet(2));
        assert(!(device.wake() && device.interrupt() && device.interrupt() && device.sleep()));
        assert(device.state()==State::fault && !device.descriptor() && !device.last().active);
    }
}

#include "wave10.inc"
#include "start.inc"
static void pciFault(unsigned initial) {
    IOPCIDevice pci;
    pci.pmcsr=initial;
    pci.stuck=true;
    FLMHLpss owner;
    controllerIO={};
    padIO={}; // any premature MMIO must fail this test
    assert(owner.start(&pci));
    assert(!owner.setPowerState(1,&owner));
    auto *timer=IOTimerEventSource::source;
    for (unsigned n=0;n<3;n++) timer->fire();
    assert(!timer->armed && !IOInterruptEventSource::source->enabled);
    assert(owner.diag.at("step")=="fault" && owner.diag.at("failure")=="PCI memory/D0");
    assert(owner.diag.at("pci_pmcsr_before")==std::to_string(initial));
    assert(owner.diag.at("pci_pmcsr")==std::to_string(initial));
    assert(pci.writes==(initial==0xffff ? 0u : 4u));
    owner.stop(&pci);
    assert(!pci.owner && !pci.enabled && OSObject::live==2);
}

int main() {
    startup();
    pciFault(0x000b);
    pciFault(0xffff);
    assert(!OSObject::live);
    controller();
    reports();
    lifecycle();
    multitouch();
    powerCycles();
    std::puts("PASS LPSS FIFO/recovery, GXTP7863 contacts/frames, HID reset/features/sleep/faults");
}
