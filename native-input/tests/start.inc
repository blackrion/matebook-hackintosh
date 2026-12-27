// SPDX-License-Identifier: MIT
#include "Parser.hpp"
#define FLMH_INPUT_ALLOW_START 1
#include "../kext/FLMHTouchpad.cpp"

#include "i8042.inc"

// Only the host consumes published ID 4 through the experimental MT2 adapter.
static MtAdapter *consumer;
static void receive(const Bytes &b) {
    if (b.at(0)==1) {assert(b.size()==30);bitmap=b;return;}
    if (b.at(0)==2) {assert(b.size()==3);media=b;return;}
    Gxtp7863Report r{};
    assert(r.decode(b.data(),b.size()) && consumer->update(r,clockNs/1000));
}

struct Pads {
    unsigned words[0x10000/4]{};
    unsigned &operator[](unsigned offset) {
        assert(offset<sizeof words && !(offset&3));
        return words[offset/4];
    }
    Registers hooks() {
        return {this,[](void *p,unsigned r){return (*static_cast<Pads *>(p))[r];},
            [](void *p,unsigned r,unsigned v){
                auto &g=*static_cast<Pads *>(p);
                if (r==0x208) {assert(v==512);g[r]&=~v;}
                else {assert(r==0x218 || r==0x960);g[r]=v;}
            },[](void *){}};
    }
};

static void startup() {
    Sim s;
    Pads g;
    controllerIO=s.hooks();
    padIO=g.hooks();
    g[0]=0x940000;
    g[12]=0x700; // synthetic PADBAR
    g[0x148]=512;
    g[0x208]=g[0x218]=1;
    g[0x960]=0x40000000;
    Community73 pin{};
    auto valid=[&]{return MeteorLake::resolve(padIO,0xe0d10000,65536,pin);};
    assert(valid() && pin.padCfg0==0x960 && pin.bit==9);
    for (unsigned reg:{0xc4,0x148,0x120,0x124,0x218,0,12}) {
        unsigned old=g[reg];
        g[reg]=reg==0xc4 ? 16 : reg==0x148 || !reg ? 0 : reg==12 ? 0xfffffff0 : 512;
        assert(!valid());
        g[reg]=old;
    }
    assert(!MeteorLake::controller(controllerIO,4096,4095));
    s.regs[0x2fc/4]=16;
    assert(!MeteorLake::controller(controllerIO,4096,4096));
    s.regs[0x2fc/4]=0;
    Capture log;
    Mt2Encoder encoder({&log,Capture::emit});
    MtAdapter adapter(encoder.sink());
    consumer=&adapter;
    unsigned paths=0;
    {
        IOPCIDevice pci;
        occupied=true;
        FLMHLpss denied;
        assert(!denied.start(&pci) && !pci.enabled && !pci.owner && OSObject::live==2);
        occupied=false;
        for (int fail:{0,1}) {
            IOWorkLoop::failAt=fail;
            FLMHLpss partial;
            assert(!partial.start(&pci) && !pci.enabled && !pci.owner && OSObject::live==3);
        }
        IOWorkLoop::failAt=-1;
        FLMHLpss owner;
        assert(owner.start(&pci) && pci.enabled && owner.IOService::pm);
        auto fire=[&]{
            clockNs+=1000000;
            g[0x208]|=512;
            g[0x960]|=2;
            IOInterruptEventSource::source->fire();
            assert(g[0x208]==1);
        };
        auto boot=[&](bool retry){
            s.writes.clear();
            s.lengths.clear();
            s.feed(hid);
            s.feed(Bytes(32));
            s.feed(Bytes(descriptor,descriptor+665));
            if (retry) IOTimerEventSource::source->fire();
            else assert(!owner.setPowerState(1,&owner));
            assert(s.read(0)==0x65 && s.read(4)==93 && s.read(0x1c)==100 &&
                   s.read(0x20)==200 && s.read(0x7c)==65542 && s.read(0x9c)==1);
            assert(g[0x218]==513 && g[0x960]==0x40800100);
            fire();
            assert(s.lengths==std::vector<size_t>({30,0,0,32,665,0,0}));
            assert(s.writes==std::vector<Bytes>({{1,0},{5,0,0,8},{5,0,0,1},{},{2,0},
                {5,0,51,3,6,0,5,0,3,3,0},{5,0,53,3,6,0,5,0,5,3,0}}));
        };
        for (unsigned cycle=0;cycle<200;cycle++) {
            boot(false);
            for (unsigned n=1;n<=5;n++) {
                for (unsigned step=0;step<4;step++) {
                    auto b=packet(step==3 ? 0 : n);
                    b[28]=uint8_t(10*(4*n+step));
                    for (unsigned i=0;i<n && step!=3;i++) {
                        unsigned x=step ? 3684 : 1842, y=step && i%2 ? 2176 : 1088;
                        b[4+i*5]=uint8_t(x); b[5+i*5]=x>>8;
                        b[6+i*5]=uint8_t(y); b[7+i*5]=y>>8;
                    }
                    if (step==2) {b[3]&=~1;b[31]=1;}
                    unsigned before=log.frames;
                    s.feed(b);
                    fire();
                    const auto &r=log.last;
                    unsigned count=n-(step==3);
                    assert(log.frames==before+1 && r.bytes[16]==count);
                    assert(r.mouse[1]==(step==2) && r.buttonChanged==(step>=2));
                    for (unsigned i=0;i<count;i++) {
                        auto *p=r.bytes+22+22*i;
                        unsigned id=(i+(step>=2))%n;
                        unsigned phase=step==0 ? 3 : step==3 || (step==2 && !id) ? 5 : 4;
                        assert(p[0]==id+1 && p[1]==phase);
                        assert(int16_t(le16(p+4))==(step ? 7869 : 257));
                        assert(int16_t(le16(p+6))==(step && id%2 ? -174 : 4891));
                        ++paths;
                    }
                }
            }
            auto *tick=IOTimerEventSource::source;
            auto *irq=IOInterruptEventSource::source;
            if (cycle%4==0) {
                // A stuck level with invalid input cannot monopolize the work loop.
                clockNs+=10000000;
                auto before=s.executed;
                for (unsigned i=0;i<17;i++) {
                    if (i<16) s.feed(packet(0));
                    g[0x208]|=512;
                    irq->fire();
                }
                assert(s.executed==before+16*32 && !irq->enabled && g[0x218]==1);
                assert(tick->armed && tick->delay==50);
                boot(true);
            } else if (cycle%4==1) {
                s.abortAt=s.executed+1;
                fire();
                for (int delay:{50,100}) {
                    assert(!irq->enabled && tick->armed && tick->delay==delay);
                    s.abortAt=s.executed+1;
                    tick->fire();
                }
                assert(tick->delay==200);
                boot(true);
            } else if (cycle%4==2) {
                // Abort after seven bytes. No incomplete input may reach HID.
                auto before=log.frames;
                s.feed(Bytes(7));
                s.abortAt=s.executed+8;
                fire();
                assert(s.source.empty() && !irq->enabled && log.frames==before);
                boot(true);
            } else {
                s.busy=true;
                fire();
                assert(g[0x218]==1 && !s.read(0x9c));
                s.busy=false;
                boot(true);
            }
            assert(!owner.setPowerState(0,&owner));
            assert(s.writes.back()==Bytes({5,0,1,8}) && !s.read(0x9c));
            assert(g[0x218]==1 && g[0x960]==0x40000000 && s.source.empty());
            assert(!tick->armed && !irq->enabled);
            g[0x208]|=512;
            auto before=s.executed;
            irq->action(irq->target,irq,1);
            tick->action(tick->target,tick);
            assert(s.executed==before && !irq->enabled && !tick->armed);
        }
        boot(false);
        typingHardware(owner,[&](IOInterruptEventSource *padIRQ,unsigned n,unsigned expected){
            clockNs+=1000000;
            auto b=packet(n);
            b[28]=uint8_t(log.frames);
            s.feed(b);
            g[0x208]|=512;
            g[0x960]|=2;
            unsigned before=log.frames;
            padIRQ->fire();
            assert(log.frames==before+1 && log.last.bytes[16]==expected);
        });
        assert(!owner.setPowerState(0,&owner));
        // Initial power-on can NACK too. Sleep cancels a queued retry, and
        // sustained failure leaves both sources disabled after three retries.
        auto *tick=IOTimerEventSource::source;
        auto *irq=IOInterruptEventSource::source;
        for (unsigned attempts:{0,3}) {
            s.abortAt=s.executed+1;
            assert(!owner.setPowerState(1,&owner) && !irq->enabled && tick->armed);
            for (unsigned i=0;i<attempts;i++) {
                assert(tick->delay==int(50u<<i));
                s.abortAt=s.executed+1;
                tick->fire();
            }
            assert(tick->armed==(attempts==0) && !irq->enabled);
            assert(!owner.setPowerState(0,&owner));
            auto before=s.executed;
            tick->action(tick->target,tick);
            assert(!tick->armed && !irq->enabled && before==s.executed);
        }
        owner.stop(&pci);
        assert(!pci.enabled && !pci.owner && !owner.IOService::pm);
    }
    consumer=nullptr;
    assert(!OSObject::live && log.frames==4008 && paths==11000);
    std::puts("PASS START=1 simulated PCI/PM/GPI0/handleReport -> MT2 25G342 parser 4008 frames, 11000 baseline paths, 200 cycles, storm/NACK/partial/busy/stale IRQ, live mock objects=0");
}
