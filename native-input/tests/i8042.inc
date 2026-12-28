// SPDX-License-Identifier: MIT
#include <algorithm>
struct KeyboardPorts {
    inline static std::deque<uint8_t> fifo;
    inline static Bytes writes;
    inline static uint8_t config=0x24;
    inline static bool configuring=false,busy=false,full=false,silent=false;
    inline static bool debris=false,aux=false,ignoreIRQ=false;
    inline static int nack=-1;
    inline static unsigned resend=0,delays=0,reads=0;
    static uint64_t now(){return clockNs/1000;}
    static void delay(){++delays;clockNs+=10000;}
    static uint8_t read(uint16_t port) {
        if (port==0x64) return (aux ? 32 : 0)|(busy ? 2 : 0)|(full || !fifo.empty());
        assert(port==0x60);
        aux=false;
        ++reads;
        if (full) return 0x1e;
        assert(!fifo.empty());
        auto value=fifo.front();
        fifo.pop_front();
        return value;
    }
    static void write(uint16_t port,uint8_t value) {
        assert(!busy);
        if (port==0x64) {
            assert(value==0x20 || value==0x60);
            if (value==0x20) fifo.push_back(config);
            else configuring=true;
            return;
        }
        assert(port==0x60);
        if (configuring) {
            config=ignoreIRQ ? value&~1 : value;
            configuring=false;
            return;
        }
        writes.push_back(value);
        if (silent) return;
        if (value==0xf5 && debris) {
            aux=true;
            fifo.push_back(0xfa); // channel two cannot acknowledge F5
            fifo.push_back(0x1e);
        }
        if (value==nack) {fifo.push_back(0xfe);return;}
        if (resend) {--resend;fifo.push_back(0xfe);}
        else fifo.push_back(0xfa);
    }
};
#define FLMH_KBD_ALLOW_START 1
#include "../keyboard/FLMHKeyboard.cpp"

static Bytes bitmap,media;
static bool held(unsigned usage) {return bitmap.at(1+usage/8)&(1u<<(usage%8));}

template<class Touch> static void typingHardware(FLMHLpss &pad,Touch touch) {
    using P=KeyboardPorts;
    auto *padIRQ=IOInterruptEventSource::source;
    auto *padTimer=IOTimerEventSource::source;
    IOService port;
    FLMHSet1Provider keyboard;
    assert(!keyboard.start(&port));
    port.ps2=true;
    occupied=true;
    assert(!keyboard.start(&port) && !port.owner);
    occupied=false;
    for (int at:{0,1}) {
        IOWorkLoop::failAt=at;
        FLMHSet1Provider partial;
        assert(!partial.start(&port) && !port.owner);
    }
    IOWorkLoop::failAt=-1;
    assert(keyboard.start(&port));
    IOMemoryDescriptor *descriptor=nullptr;
    assert(!static_cast<IOHIDDevice *>(IOService::keyboard)->newReportDescriptor(&descriptor));
    const Bytes consumer={5,12,9,1,0xa1,1,0x85,2,0x19,0,0x2a,0x2a,2,
                          0x15,0,0x26,0x2a,2,0x75,16,0x95,1,0x81,0,0xc0};
    assert(descriptor->bytes.size()>=consumer.size() &&
           std::equal(consumer.rbegin(),consumer.rend(),descriptor->bytes.rbegin()));
    descriptor->release();
    IOService::pad=&pad;
    auto *irq=IOInterruptEventSource::source;
    auto *timer=IOTimerEventSource::source;
    auto scan=[&](Bytes bytes) {
        assert(P::fifo.empty());
        P::fifo.assign(bytes.begin(),bytes.end());
        irq->fire();
        assert(P::fifo.empty());
    };
    auto output=[&](uint8_t bits) {
        IOMemoryDescriptor out;
        out.bytes={1,bits};
        assert(!static_cast<IOHIDDevice *>(IOService::keyboard)->setReport(&out,kIOHIDReportTypeOutput,1));
        timer->fire();
    };
    auto power=[&](bool on){assert(!keyboard.setPowerState(on,&port));};
    const auto allocated=IOBufferMemoryDescriptor::allocations;
    for (unsigned i=0;i<200;i++) {
        P::writes.clear();
        power(true);
        assert(P::config==0x65 && irq->enabled && timer->armed);
        assert(P::writes==Bytes({0xf5,0xf6,0xf0,2,0xed,uint8_t(i ? 6 : 0),0xf4}));
        scan({0x2a,0xe0,0x1d});
        assert(held(225) && held(228));
        if (!i) touch(padIRQ,2,2);
        scan({0x1e});
        assert(held(4) && held(225) && held(228));
        if (!i) {
            for (unsigned j=0;j<5;j++) {
                clockNs+=48000000;
                touch(padIRQ,5,2);
            }
            clockNs+=5000000;
            touch(padIRQ,5,5);
            touch(padIRQ,0,5);
            scan({0x9e,0xaa,0xe0,0x9d,0x3a});
            assert(!held(4) && !held(225) && !held(228) && held(57));
            P::writes.clear();
            P::resend=1;
            P::fifo.push_back(0xba);
            output(2);
            assert(!held(57) && P::writes==Bytes({0xed,0xed,4}));
            output(3);
            assert(P::writes==Bytes({0xed,0xed,4,0xed,6}));
        }
        scan({0xe0,0x48,0xe0,0x30});
        assert(held(82) && media==Bytes({2,0xe9,0}));
        scan(i%2 ? Bytes{0xe1,0x1d} : Bytes{0xe0});
        IOHIDDevice::rejectID=i%2 ? 1 : 2; // fail first break, no further IRQ before sleep
        power(false);
        assert(P::config==0x24 && !irq->enabled && !timer->armed);
        Bytes empty(30);
        empty[0]=1;
        assert(bitmap==empty && media==Bytes({2,0,0}));
        assert(IOHIDDevice::rejectID==-1 && IOBufferMemoryDescriptor::allocations==allocated);
        irq->action(irq->target,irq,1);
        timer->action(timer->target,timer);
        assert(!irq->enabled && !timer->armed);
    }
    power(true);
    auto &ring=IOService::keyboard->historyProperty->values;
    assert(ring.size()==33 && !ring[0]->value); // 200 cycles of mapped keys
    auto stat=[](const char *key){return std::stoull(IOService::keyboard->diag.at(key));};
    auto refresh=[&]{for (unsigned i=0;i<40;i++) timer->fire();};
    assert(stat("led_syncs")==203 && stat("last_e0")==0xe030);
    auto frames=stat("keyboard_frames"),selectors=stat("consumer_frames"),interrupts=stat("irq1");
    scan({0xe0,0x77,0xe0,0xf7});
    assert(ring[0]->value==2 && ring[1]->value==0xe077 && ring[2]->value==0xe0f7);
    assert(media==Bytes({2,0,0}));
    refresh();
    assert(stat("unknown_scans")==2 && stat("last_e0")==0xe0f7 && stat("irq1")==interrupts+1);
    assert(stat("keyboard_frames")==frames+2 && stat("consumer_frames")==selectors+2);
    IOHIDDevice::rejectID=2;
    scan({0xe0,0x30});
    irq->action(irq->target,irq,3);
    refresh();
    assert(stat("consumer_frames")==selectors+3 && stat("irq1")==interrupts+5);
    assert(stat("last_e0")==0xe030 && stat("recoveries")==0);
    scan({0xe0,0x7b,0xe0,0xfb,0x59,0xd9});
    assert(ring[0]->value==6 && ring[3]->value==0xe07b && ring[4]->value==0xe0fb);
    assert(ring[5]->value==0x59 && ring[6]->value==0xd9);
    for (unsigned i=0;i<40;i++) scan({0xe0,uint8_t(i%2 ? 0xf9 : 0x79)});
    assert(ring[0]->value==46);
    for (unsigned i=1;i<=32;i++) assert(ring[i]->value==(i%2 ? 0xe079u : 0xe0f9u));
    timer->fire();
    for (unsigned i=0;i<64;i++) irq->fire();
    assert(irq->enabled);
    irq->fire();
    assert(!irq->enabled && timer->delay==50);
    timer->fire();
    assert(irq->enabled && stat("recoveries")==1);
    power(false);
    P::debris=P::aux=true;
    P::fifo={0x08,0x30};
    power(true);
    assert(irq->enabled && P::fifo.empty() && !held(4) && !held(5));
    P::debris=false;
    power(false);
    for (int optional:{0xf6,0xf0,2,0xed}) {
        P::writes.clear();
        P::nack=optional;
        power(true);
        assert(irq->enabled && timer->armed && P::config==0x65 && P::writes.back()==0xf4);
        assert(std::count(P::writes.begin(),P::writes.end(),optional)==3);
        scan({0x1e});
        assert(held(4));
        scan({0x9e});
        assert(!held(4));
        if (optional==0xed) {
            P::nack=-1;
            P::writes.clear();
            timer->fire();
            assert(P::writes==Bytes({0xed,6})); // unchanged desired state after wake NACK
            P::nack=0xed;
            output(1);
            P::nack=-1;
            P::writes.clear();
            for (int i=0;i<3;i++) timer->fire();
            assert(P::writes==Bytes({0xed,2}));
            assert(irq->enabled && timer->delay==25);
        }
        power(false);
    }
    P::nack=0xf4;
    power(true);
    assert(!irq->enabled && timer->delay==50 && P::config==0x24);
    power(false);
    P::nack=-1;
    P::ignoreIRQ=true;
    power(true);
    assert(!irq->enabled && timer->delay==50 && P::config==0x24);
    power(false);
    P::ignoreIRQ=false;
    P::busy=true;
    P::delays=0;
    power(true);
    assert(!irq->enabled && P::delays==200);
    P::busy=false;
    P::full=true;
    P::reads=0;
    timer->fire();
    assert(!irq->enabled && P::reads==64);
    P::full=false;
    P::silent=true;
    P::delays=0;
    timer->fire();
    assert(!irq->enabled && P::delays==2000);
    P::silent=false;
    P::resend=6;
    timer->fire();
    assert(!irq->enabled && P::resend==3);
    timer->fire();
    assert(!irq->enabled && !timer->armed && !P::resend);
    keyboard.stop(&port);
    assert(!port.owner);
    IOService::pad=IOService::keyboard=nullptr;
    IOInterruptEventSource::source=padIRQ;
    IOTimerEventSource::source=padTimer;
    std::puts("PASS START=1 i8042 IRQ1 -> HID -> FLMHLpss -> MT2 2/5 fingers, boot AUX/scans, optional NACK, IRQ readback, LED ACK/RESEND + NACK resync, IBF/OBF, storm, 200 held-key PM cycles with rejected breaks");
}
