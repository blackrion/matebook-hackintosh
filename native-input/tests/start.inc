// SPDX-License-Identifier: MIT
#include "Parser.hpp"
// Decode the HID short items independently of the device implementation.
static void checkDescriptor(const Bytes &b) {
    unsigned page=0,usage=0,size=0,count=0,id=0,bits[256]{};
    std::vector<unsigned> pairs;
    for (size_t i=0;i<b.size();) {
        unsigned tag=b.at(i++), n=tag&3, value=0;
        assert(n<=2);
        for (unsigned j=0;j<n;j++) value|=unsigned(b.at(i++))<<(8*j);
        switch (tag&0xfc) {
            case 0x04: page=value; break;
            case 0x08: usage=value; break;
            case 0xa0: pairs.push_back(page<<16|usage); break;
            case 0x74: size=value; break;
            case 0x94: count=value; break;
            case 0x84: id=value; assert(id==2 || id==63 || id==68); break;
            case 0x80: bits[id]+=size*count; break;
        }
    }
    assert(pairs==std::vector<unsigned>({0x10002,0x10001,0xd0005,0xff00000c}));
    assert(bits[2]==56 && bits[63]==128 && bits[68]==1387*8 && !bits[0]);
}
#define FLMH_INPUT_ALLOW_START 1
#include "../kext/FLMHTouchpad.cpp"

#include "i8042.inc"
#include "features.inc"

static Capture *consumer;
static unsigned edges;
static uint8_t button;
static void receive(const Bytes &b) {
    if (b.at(0)==1) {assert(b.size()==30);bitmap=b;return;}
    if (b.at(0)==2 && b.size()==3) {media=b;return;}
    if (b.at(0)==2) {
        assert(b.size()==8 && b[1]!=button && b==Bytes({2,b[1],0,0,0,0,0,0}));
        parseMouse(b.data());
        button=b[1];
        ++edges;
        return;
    }
    Mt2Report wire{};
    assert(b.at(0)==0x44 && b.size()<=sizeof wire.bytes);
    wire.size=unsigned(b.size());
    memcpy(wire.bytes,b.data(),wire.size);
    const auto previous=consumer->last.mouse[1];
    wire.buttonChanged=previous!=button;
    wire.mouse[1]=button;
    assert(Capture::emit(consumer,wire));
}

struct Pads {
    Sim *bus=nullptr;
    unsigned expectedReads=0;
    bool locked=false,denyHost=false;
    unsigned words[0x10000/4]{};
    unsigned &operator[](unsigned offset) {
        assert(offset<sizeof words && !(offset&3));
        return words[offset/4];
    }
    Registers hooks() {
        return {this,[](void *p,unsigned r){return (*static_cast<Pads *>(p))[r];},
            [](void *p,unsigned r,unsigned v){
                auto &g=*static_cast<Pads *>(p);
                if (r==0x208) {
                    assert(v==512 && !(g[0x218]&512));
                    if (g.expectedReads) {
                        assert(g.bus->lengths.size()>=g.expectedReads);
                        g.expectedReads=0;
                    }
                    g[r]&=~v;
                }
                else if (r==0x148) {if (!g.denyHost) g[r]=v;}
                else if (r==0x960 && g.locked) assert(false);
                else {assert(r==0x218 || r==0x960);g[r]=v;}
            },[](void *){}};
    }
};

static void startup() {
    Sim s;
    Pads g;
    g.bus=&s;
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
    for (unsigned reg:{0xc4,0,12}) {
        unsigned old=g[reg];
        g[reg]=reg==0xc4 ? 16 : reg==0x148 || !reg ? 0 : reg==12 ? 0xfffffff0 : 512;
        assert(!valid());
        g[reg]=old;
    }
    g[0x148]=1;
    g[0x218]=513;
    g[0x124]=512;
    assert(valid());
    GpioInt73 bios(pin);
    g.denyHost=true;
    assert(!bios.prepare() && g[0x218]==513);
    g.denyHost=false;
    assert(bios.prepare() && g[0x148]==513 && g[0x218]==1);
    g[0x208]|=512;
    assert(bios.arm() && bios.pending(8));
    bios.quiet();
    assert(g[0x148]==1 && g[0x218]==513 && g[0x960]==0x40000000);
    g.locked=true;
    g[0x120]=512;
    assert(valid() && !GpioInt73(pin).prepare());
    g[0x960]=0x40800100;
    GpioInt73 locked(pin);
    assert(locked.prepare() && locked.arm());
    locked.quiet();
    g.locked=false;
    g[0x960]=0x40000000;
    g[0x120]=g[0x124]=0;
    g[0x148]=512;
    g[0x218]=1;
    MeteorLake::Probe probe{};
    assert(!MeteorLake::controller(controllerIO,4096,4095,probe));
    s.regs[0x2fc/4]=16;
    assert(!MeteorLake::controller(controllerIO,4096,4096,probe) && !s.ticks);
    s.regs[0x2fc/4]=0;
    s.regs[0x204/4]=4;
    assert(MeteorLake::controller(controllerIO,4096,4096,probe));
    assert(probe.before==4 && probe.after==7 && probe.clock==0);
    s.type=0;
    assert(!MeteorLake::controller(controllerIO,4096,4096,probe));
    s.type=0x44570140;
    Capture log;
    consumer=&log;
    unsigned paths=0;
    {
        IOPCIDevice pci;
        FLMHLpss denied;
        IOService::gpioTimeout=true;
        assert(!denied.start(&pci) && !pci.enabled && !pci.owner && OSObject::live==2);
        IOService::gpioTimeout=false;
        occupied=true;
        assert(!denied.start(&pci) && !pci.enabled && !pci.owner && OSObject::live==2);
        occupied=false;
        for (int fail:{0,1}) {
            IOWorkLoop::failAt=fail;
            FLMHLpss partial;
            assert(!partial.start(&pci) && !pci.enabled && !pci.owner && OSObject::live==3);
        }
        IOWorkLoop::failAt=-1;
        FLMHLpss owner;
        pci.pmcsr=0x000b;
        assert(owner.start(&pci) && pci.enabled && owner.IOService::pm);
        auto fire=[&]{
            clockNs+=1000000;
            g[0x208]|=512;
            g[0x960]&=~2u;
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
            assert(owner.diag.at("step")=="waiting_reset" && owner.diag.at("hid_desc_ok")=="1");
            assert(owner.diag.at("hid_desc_words")=="001e 0100 0299 0002 0003 0020 0004 0000 0005 0006 27c6 01e0 8606 0000 0000");
            g.expectedReads=4;
            fire();
            assert(!g.expectedReads && owner.diag.at("step")=="streaming" && owner.diag.at("reset_done")=="1");
            handshake(IOHIDDevice::trackpad);
            assert(s.lengths==std::vector<size_t>({30,0,0,32,665,0,0}));
            assert(s.writes==std::vector<Bytes>({{1,0},{5,0,0,8},{5,0,0,1},{},{2,0},
                {5,0,51,3,6,0,5,0,3,3,0},{5,0,53,3,6,0,5,0,5,3,0}}));
        };
        for (unsigned cycle=0;cycle<200;cycle++) {
            if (cycle==1) pci.pmcsr=0x810b; // resume with PME enabled and pending
            boot(false);
            assert(pci.enabled && pci.writes==(cycle ? 2u : 1u));
            assert(pci.pmcsr==(cycle ? 0x8108u : 8u));
            assert(owner.diag.at("pci_pmcsr_before")==std::to_string(cycle>1 ? 0x8108 : cycle ? 0x810b : 11));
            assert(owner.diag.at("pci_pmcsr")==std::to_string(pci.pmcsr));
            auto snapshots=owner.snapshots;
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
            assert(owner.snapshots==snapshots);
            auto *tick=IOTimerEventSource::source;
            auto *irq=IOInterruptEventSource::source;
            if (cycle%4==0) {
                // A stuck level with zero-contact reports cannot monopolize the work loop.
                clockNs+=10000000;
                auto before=s.executed;
                auto frames=log.frames;
                for (unsigned i=0;i<17;i++) {
                    if (i<16) s.feed(packet(0));
                    g[0x208]|=512;
                    irq->fire();
                }
                assert(log.frames==frames+16 && !log.last.bytes[16]);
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
            auto down=packet(2);
            down[31]=1;
            s.feed(down);
            fire();
            assert(button && log.last.bytes[23]==3);
            down[28]=10;
            down[4]+=40;
            s.feed(down);
            fire();
            assert(button && log.last.bytes[23]==4);
            assert(!owner.setPowerState(0,&owner));
            assert(!log.needsTail && log.tails>=6);
            assert(!button && log.last.bytes[16]==2 && log.last.bytes[23]==5 && log.last.bytes[45]==5);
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
        // Reject the path after accepting a click. Cleanup must release the
        // physical button and reuse the uncommitted sequence number.
        auto click=packet(1);
        click[31]=1;
        IOHIDDevice::rejectID=0x44;
        s.feed(click);
        fire();
        assert(IOHIDDevice::trackpad->diag.at("input_frames_failed")=="1");
        assert(!button && edges==2402 && !log.last.bytes[16]);
        boot(true);
        typingHardware(owner,[&](IOInterruptEventSource *padIRQ,unsigned n,unsigned expected){
            clockNs+=1000000;
            auto b=packet(n);
            b[28]=uint8_t(log.frames);
            s.feed(b);
            g[0x208]|=512;
            g[0x960]&=~2u;
            unsigned before=log.frames;
            padIRQ->fire();
            assert(log.frames==before+1 && log.last.bytes[16]==expected);
        });
        assert(!owner.setPowerState(0,&owner));
        auto *tick=IOTimerEventSource::source;
        auto *irq=IOInterruptEventSource::source;
        assert(log.frames==5409 && edges==2402 && paths==11000);
        const auto live=OSObject::live;
        const auto buffers=IOBufferMemoryDescriptor::allocations;
        const auto initialTails=log.tails;
        for (unsigned cycle=0;cycle<500;++cycle) {
            const unsigned fault=cycle%5;
            const auto start=clockNs;
            g[0x208]|=512; // stale level before every resume
            if (fault==0) {
                pci.pmcsr=0x810b;
                pci.d3Reads=2;
                boot(false);
                assert(!pci.d3Reads && pci.pmcsr==0x8108 && clockNs-start>=30000000);
            } else if (fault==1) {
                // Descriptor NACKs until 250 ms. The next deadline is 350 ms.
                const auto ready=start+250000000;
                for (unsigned i=0;i<3;++i) {
                    assert(clockNs+(i ? tick->delay*1000000ull : 0)<ready);
                    s.abortAt=s.executed+1;
                    if (!i) assert(!owner.setPowerState(1,&owner));
                    else tick->fire();
                    assert(!irq->enabled && tick->delay==int(50u<<i));
                    assert(owner.diag.at("i2c_abort_src")=="1" && owner.diag.at("step")=="retry");
                }
                assert(clockNs+tick->delay*1000000ull>=ready);
                boot(true);
                assert(clockNs-start>=350000000 && owner.diag.at("retries")=="3");
            } else if (fault==2) {
                s.feed(hid);
                assert(!owner.setPowerState(1,&owner));
                for (unsigned i=0;i<17;++i) {
                    g[0x208]|=512;
                    if (i<16) s.feed(packet(1)); // pending pre-RESET input
                    irq->fire();
                }
                assert(!irq->enabled && g[0x218]==1 && tick->delay==50);
                assert(owner.diag.at("failure")=="IRQ" && s.source.empty());
                boot(true);
            } else {
                boot(false);
                s.feed(Bytes(7));
                if (fault==3) s.cutAt=s.executed+8;
                else s.abortAt=s.executed+8;
                auto frames=log.frames;
                fire();
                assert(!irq->enabled && tick->armed && log.frames==frames && s.source.empty());
                assert(owner.diag.at("i2c_last_result")== (fault==3 ? "6" : "2"));
                assert(owner.diag.at("i2c_abort_src")== (fault==3 ? "0" : "1"));
                s.offline=false;
                boot(true);
            }
            assert(irq->enabled && tick->armed && owner.diag.at("step")=="streaming");
            auto held=packet(1);
            held[31]=1;
            s.feed(held);
            fire();
            assert(button && log.last.bytes[23]==3);
            if (cycle%2) IOHIDDevice::rejectID=0x44;
            assert(!owner.setPowerState(0,&owner));
            assert(!button && !log.needsTail && log.tails==initialTails+cycle+1);
            assert(!tick->armed && !irq->enabled && g[0x218]==1 && !s.read(0x9c));
            assert(owner.diag.at("step")=="off" && owner.diag.at("power_state")=="0");
            auto &stats=IOHIDDevice::trackpad->diag;
            assert(stats.at("lift_tails")==std::to_string(log.tails));
            assert(stats.at("input_frames_failed")==std::to_string(1+(cycle+1)/2));
            assert(OSObject::live==live && IOBufferMemoryDescriptor::allocations==buffers);
        }
        std::puts("PASS A3 500/500 streaming, D3hot 30ms, GXTP ready 250ms, RESET storm, mid-read power cut/TX_ABRT, 500 tails, no buffer allocations");
        // Sleep cancels a queued retry. Sustained failure stops both sources.
        for (unsigned attempts:{0,3}) {
            s.abortAt=s.executed+1;
            assert(!owner.setPowerState(1,&owner) && !irq->enabled && tick->armed);
            for (unsigned i=0;i<attempts;i++) {
                assert(tick->delay==int(50u<<i));
                s.abortAt=s.executed+1;
                tick->fire();
            }
            assert(owner.diag.at("step")== (attempts ? "fault" : "retry"));
            assert(owner.diag.at("i2c_abort_src")=="1" && owner.diag.at("i2c_last_result")=="2");
            assert(tick->armed==(attempts==0) && !irq->enabled);
            assert(!owner.setPowerState(0,&owner));
            auto before=s.executed;
            tick->action(tick->target,tick);
            assert(!tick->armed && !irq->enabled && before==s.executed);
        }
        g[0x120]=512;
        g[0x960]=0x40800100;
        g.locked=true;
        s.feed(hid);
        assert(!owner.setPowerState(1,&owner));
        assert(owner.diag.at("gpio_locked_reuse")=="1");
        auto spurious=std::stoul(owner.diag.at("irq_spurious"));
        irq->fire();
        clockNs+=5000000000ull;
        tick->fire();
        assert(owner.diag.at("failure")=="RESET timeout");
        assert(std::stoul(owner.diag.at("irq_spurious"))==spurious+1);
        assert(!owner.setPowerState(0,&owner));
        owner.stop(&pci);
        assert(!pci.enabled && !pci.owner && !owner.IOService::pm);
    }
    consumer=nullptr;
    assert(!OSObject::live && log.frames==6409 && edges==3402 && paths==11000);
    std::printf("PASS START=1 simulated PCI/PM/GPI0/handleReport -> MT2 25G342 parser 6409 samples + %u tails, 3402 mouse edges, 11000 baseline paths, 200 cycles + V2 Feature handshake, storm/NACK/partial/busy/stale IRQ, live mock objects=0\n",log.tails);
}
