// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <chrono>
#include "../XeGraphics/hw/MTL.hpp"
#include <map>
#include <string>
#include "GFX0.hpp"
#include "../XeGraphics/hw/Diag.hpp"
static unsigned elapsed=0;
static void IOSleep(unsigned ms) { assert(ms==10); elapsed+=ms; }
#include "../XeGraphics/hw/Owner.hpp"
#include "../XeFramebuffer/hw/GOP.hpp"

enum Failure { OK, WrongID, Busy, Memory, Map, Short, Aperture, Master, Buffer, Wire, Command,
               Bind, Segment, Split, Overflow, NoIRQ, Source, Loop, Add, Unstable };
static Failure fail;
static int alive, bound, calls, reads;
static bool msix;
static unsigned segments;
using UInt64 = uint64_t;
using UInt32 = uint32_t;
constexpr int kernel_task=0, kIODirectionInOut=3, kIOMemoryPhysicallyContiguous=16,
    kIODMACommandOutputHost64=1,
    kIOPCIConfigCommand=4, kIOPCIConfigBaseAddress2=24, kIOMapInhibitCache=256, kIOMapWriteCombineCache=512,
    kIOInterruptTypePCIMessagedX=0x20000, kIOInterruptTypePCIMessaged=0x10000,
    kIOReturnSuccess=0;
struct IOBufferMemoryDescriptor {
    void *data;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int,int flags,unsigned n,uint64_t mask) {
        assert(mask==0x3ffffffff000ULL);
        assert(flags==(kIODirectionInOut|(n==xe::mtl::pixelBytes ? 0 :
               n==8192 ? kIOMapWriteCombineCache : n>4096 ? kIOMapInhibitCache:kIOMemoryPhysicallyContiguous)));
        if (fail==Buffer) return nullptr;
        ++alive;
        return new IOBufferMemoryDescriptor{aligned_alloc(4096,n)};
    }
    void *getBytesNoCopy() { return data; }
    unsigned refs=1, wires=0, bindings=0;
    int prepare(int direction) {
        assert(direction==kIODirectionInOut && !wires);
        if (fail==Wire) return 1;
        ++wires;
        return 0;
    }
    void complete(int direction) {
        assert(direction==kIODirectionInOut && wires==1 && !bindings);
        --wires;
    }
    unsigned readBytes(unsigned offset,void *dst,unsigned n) {
        assert(wires);
        __builtin_memcpy(dst,static_cast<char *>(data)+offset,n);
        return n;
    }
    void retain() { ++refs; }
    void release() {
        assert(refs);
        if (--refs) return;
        assert(!wires && !bindings);
        --alive; free(data); delete this;
    }
};
using IOMemoryDescriptor=IOBufferMemoryDescriptor;
struct IODMACommand {
    enum { kMapped };
    unsigned bytes;
    struct Segment64 { UInt64 fIOVMAddr, fLength; };
    static IODMACommand *withSpecification(int,int bits,unsigned n,int,unsigned limit,int align) {
        assert(bits==46 && n==limit && align==4096);
        if (fail==Command) return nullptr;
        ++alive;
        return new IODMACommand{n};
    }
    IOMemoryDescriptor *memory=nullptr;
    const IOMemoryDescriptor *getMemoryDescriptor() const { return memory; }
    int setMemoryDescriptor(IOBufferMemoryDescriptor *d) {
        assert(d->wires && !memory);
        memory=d;
        d->retain();
        ++d->bindings;
        ++bound;
        return fail==Bind;
    }
    int gen64IOVMSegments(UInt64 *off,Segment64 *s,UInt32 *n) {
        bool scattered=bytes>4096;
        assert(*n==(scattered?16u:1u));
        if (bytes==xe::mtl::pixelBytes || bytes==8192) {
            if (bytes!=8192) ++segments;
            UInt32 copied=0;
            while (copied<*n && *off<bytes) {
                s[copied++]={0x400000ull+2*(*off),4096};
                *off+=4096;
            }
            *n=copied;
            return 0;
        }
        *n=1;
        if (*off) {
            assert(*off==4096);
            *off+=8192;
            *s={fail==Overflow?1ull<<46:0x800000ull,8192};
            return 0;
        }
        *off=fail==Split?2048:4096;
        *s={fail==Overflow && !scattered?1ull<<46:0x400000ull,*off};
        return fail==Segment;
    }
    void clearMemoryDescriptor() {
        assert(memory && memory->wires && memory->bindings);
        --memory->bindings;
        memory->release();
        memory=nullptr;
        --bound;
    }
    void release() { assert(!memory); --alive; delete this; }
};
struct IOService {
    int getInterruptType(int i,int *type) {
        if (fail==NoIRQ || i>(msix?2:1)) return 1;
        if (i==2) { *type=kIOInterruptTypePCIMessagedX; return 0; }
        *type=i?kIOInterruptTypePCIMessaged:0;
        return 0;
    }
};
struct IOMemoryMap {
    unsigned getVirtualAddress() { return 4096; }
    uint64_t getPhysicalAddress() { return gfx0::bar2; }
    uint64_t getLength() { return gfx0::apertureBytes; }
    void release() { --alive; delete this; }
};
struct IOPCIDevice : IOService {
    IOService *opened=nullptr;
    unsigned cmd=0;
    bool open(IOService *client) {
        if (opened || fail==Busy) return false;
        opened=client;
        return true;
    }
    void close(IOService *client) { assert(opened==client); opened=nullptr; }
    unsigned pm=0, writes=0;
    bool stuck=false;
    unsigned findPCICapability(unsigned id,uint8_t *cap) {
        assert(id==1);
        *cap=0x80;
        return 1;
    }
    unsigned configRead16(int off) {
        if (off==4) return cmd;
        assert(off==0x84 && (!writes || elapsed>=10));
        return pm;
    }
    void configWrite16(int off,unsigned val) {
        assert(off==0x84 && val==(pm&0x7ffc) && !writes);
        ++writes;
        if (!stuck) pm=val|(pm&0x8000);
    }
    void setMemoryEnable(bool v) { if (fail!=Memory) cmd=(cmd&~2u)|(v?2:0); }
    void setBusLeadEnable(bool v) { if (fail!=Master) cmd=(cmd&~4u)|(v?4:0); }
    IOMemoryMap *mapDeviceMemoryWithRegister(int,int) {
        if (fail==Aperture) return nullptr;
        ++alive;
        return new IOMemoryMap;
    }
};
struct IOInterruptEventSource {
    using Action=void (*)();
    Action callback;
    bool enabled=false;
    static IOInterruptEventSource *interruptEventSource(IOService *,Action a,IOService *,int i) {
        assert(i==(msix?2:1));
        if (fail==Source) return nullptr;
        ++alive;
        return new IOInterruptEventSource{a};
    }
    void enable() { enabled=true; }
    void disable() { enabled=false; }
    void release() { assert(!enabled); --alive; delete this; }
};
struct IOWorkLoop {
    static IOWorkLoop *workLoop() {
        if (fail==Loop) return nullptr;
        ++alive;
        return new IOWorkLoop;
    }
    int addEventSource(IOInterruptEventSource *) { return fail==Add; }
    void removeEventSource(IOInterruptEventSource *s) { assert(!s->enabled); }
    void release() { --alive; delete this; }
};
namespace xe {
struct Bar0 {
    bool held=false;
    static bool matches(IOPCIDevice *) { return matchesPCI(fail==WrongID ? 0xffffffff : gfx0::primary); }
    bool attach(IOPCIDevice *,XeMMIO &io) {
        if (fail==Map || !validBAR(gfx0::bar0,4096,gfx0::mmioBytes,false)) return false;
        held=true;
        ++alive;
        io.load=[](void *,uint32_t r)->uint32_t {
            ++reads;
            switch (r) {
                case 0x70008: return 0xc0000000;
                case 0x60400: return 0x8a100006;
                case 0x70180: return 0x82100000;
                case 0x7019c: return fail==Unstable && reads>12?0x2000:0x1000;
                case 0x701ac: return 0x1000;
                case 0x70188: return 180;
                case 0x70190: return (1919u<<16)|2879;
                case 0x60000: return (3249u<<16)|2879;
                case 0x6000c: return (2047u<<16)|1919;
                case 0x70030: return 0x20;
                case 0x7018c: case 0x701a4: return 0;
                default: abort();
            }
        };
        io.store=[](void *,uint32_t,uint32_t){ abort(); };
        return true;
    }
    uint64_t *gsm() { static uint64_t p; return fail==Short?nullptr:&p; }
    void detach() { if (held) --alive; held=false; }
};
}
#include "../XeGraphics/hw/Binding.hpp"
#include "../XeGraphics/hw/IRQSource.hpp"
static bool start(IOPCIDevice &pci) {
    IOService client;
    xe::PCIBinding hw;
    xe::GraphicsDiag diag;
    if (!hw.probe(&pci,&client,diag.pci)) return false;
    assert(!(diag.pci.pmcsr&3) && (diag.pci.command&2));
    xe::GOP g{};
    auto view=xe::DisplayRead::from(hw.io);
    assert(view.read(0x180000)==~0u && view.read(0x3fffc)==~0u && view.read(0x70009)==~0u);
    if (!xe::GOP::probe(view,g)) return false;
    assert(g.linear() && !g.linear(2));
    auto bad=g;
    bad.ddi^=1<<20;
    assert(!bad.native());
    bad=g;
    bad.h++;
    assert(!bad.native());
    bad=g;
    bad.stride++;
    assert(!bad.linear());
    g.ctl|=5<<10;
    assert(!g.linear());
    if (!hw.enableDMA()) return false;
    auto b=xe::DMAStorage::allocate(4096);
    if (!b.ref) return false;
    assert(bound==1 && b.pa==0x400000);
    xe::IRQSource irq;
    bool ok=irq.listen(&pci,&client,[]{ ++calls; });
    if (ok) {
        assert(irq.mode==(msix?2u:1u));
        std::thread worker([&]{ assert(irq.irq->enabled); irq.irq->callback(); });
        worker.join();
    }
    irq.disconnect();
    irq.disconnect();
    delete static_cast<xe::DMAStorage *>(b.ref);
    return ok;
}
// Model IOPropertyMatch and asynchronous re-registration on the same nub.
struct Nub {
    bool ready=false, installed=false, queued=false, reject=false;
    unsigned starts=0;
    bool setProperty(const char *key,bool value) {
        assert(std::string(key)=="XeFramebufferReady" && value);
        ready=!reject;
        return ready;
    }
    void removeProperty(const char *key) {
        assert(std::string(key)=="XeFramebufferReady");
        ready=false;
    }
    void registerService(unsigned options) { assert(options==8); queued=true; }
    void match() { if (installed && ready && !starts) ++starts; }
    void loadGraphics() { installed=true; match(); }
    void flush() { assert(queued); queued=false; match(); }
};
static void ordering() {
    struct Root { bool inactive; bool isInactive() { return inactive; } } root{true};
    Nub delayed;
    delayed.loadGraphics();
    assert(!xe::DisplayMatch::surface(&delayed,&root,8) && !delayed.queued);
    root.inactive=false;
    assert(xe::DisplayMatch::surface(&delayed,&root,8) && !delayed.starts);
    struct Watch {
        Nub *nub;
        bool removed=false;
        void remove() { assert(nub->ready); removed=true; }
    } watch{&delayed};
    auto observer=&watch;
    xe::DisplayMatch::stop(&delayed,observer);
    delayed.flush();
    assert(!observer && watch.removed && !delayed.ready && !delayed.starts);
    for (bool graphicsFirst:{false,true}) {
        Nub nub;
        if (graphicsFirst) nub.loadGraphics();
        assert(!nub.starts && xe::DisplayMatch::publish(&nub,8));
        nub.flush();
        if (!graphicsFirst) nub.loadGraphics();
        assert(nub.starts==1);
        xe::DisplayMatch::withdraw(&nub);
        assert(!nub.ready);
    }
    Nub stopped;
    stopped.loadGraphics();
    assert(xe::DisplayMatch::publish(&stopped,8));
    xe::DisplayMatch::withdraw(&stopped);
    stopped.flush();
    stopped.reject=true;
    assert(!xe::DisplayMatch::publish(&stopped,8) && !stopped.queued && !stopped.starts);
}
static void coexistence() {
    struct Framebuffer : IOService {
        unsigned calls=0, reject=0;
        bool setProperty(const char *key,uint64_t value,unsigned bits) {
            if (!calls) assert(std::string(key)=="IOFBDependentID" && value==gfx0::registryID && bits==64);
            else assert(std::string(key)=="IOFBDependentIndex" && !value && bits==32);
            return ++calls!=reject;
        }
    } fb;
    for (unsigned failure:{1u,2u}) {
        Framebuffer broken;
        broken.reject=failure;
        assert(!xe::identifyDisplay(&broken,gfx0::registryID) && broken.calls==failure);
    }
    assert(!xe::identifyDisplay(&fb,0) && !fb.calls);
    assert(xe::identifyDisplay(&fb,gfx0::registryID) && fb.calls==2);
    assert(!xe::matchesPCI(uint32_t(gfx0::subsystem)<<16 | gfx0::subvendor));
    assert(!xe::validRange(uint32_t(gfx0::bar2),gfx0::apertureBytes,true));
    assert(xe::validRange(gfx0::bar2,gfx0::apertureBytes,true));
    IOPCIDevice pci;
    xe::PCIState initial, state;
    xe::Bar0 display;
    xe::XeMMIO io{};
    uint16_t changed=0;
    assert(xe::prepareDisplay(&pci,initial,changed,display,io,IOSleep));
    assert(changed==2 && pci.cmd==2 && !pci.opened && alive==1);
    xe::GOP boot{}, sibling{};
    assert(xe::GOP::probe(xe::DisplayRead::from(io),boot) && boot.linear());
    IOService gpu;
    xe::PCIBinding hw, rival;
    assert(hw.probe(&pci,&gpu,state) && pci.opened==&gpu && alive==3);
    assert(!rival.probe(&pci,&fb,state) && pci.opened==&gpu);
    assert(xe::GOP::probe(xe::DisplayRead::from(hw.io),sibling) &&
           !__builtin_memcmp(&boot,&sibling,sizeof(boot)));
    assert(pci.cmd==2 && hw.enableDMA() && pci.cmd==6);
    hw.close();
    assert(!pci.opened && pci.cmd==2 && alive==1 && display.held);
    display.detach();
    assert(!alive);
    puts("XeTier3 GFX0 high BARs, controller identity, shared display + sole PCI/DMA owner passed");
}
static void scanoutCost() {
    using namespace xe::mtl;
    using Storage=xe::DMAStorage;
    uint64_t table[dptBytes/8]{};
    xe::Block surfaces[3]{};
    auto start=std::chrono::steady_clock::now();
    for (auto &pixels:surfaces) {
        pixels=Storage::allocate(pixelBytes,xe::CacheMode::Default,true);
        assert(pixels.ref);
        auto calls=segments;
        assert(tile4({nullptr,table,0,dptBytes},pixels,11520,Storage::page));
        assert(segments==calls && table[59*128+89]==pte(0x400000ull+5399*8192,2));
    }
    auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    assert(segments==3*((5400+15)/16) && us<100000);
    printf("3 x 5400 scattered pages + DPT: %lld us, %u DMA batches\n",static_cast<long long>(us),segments);
    for (auto b:surfaces) delete static_cast<Storage *>(b.ref);
    assert(!alive && !bound);
}
int main() {
    scanoutCost();
    auto ads=xe::DMAStorage::allocate(8192,xe::CacheMode::WriteCombine,true);
    assert(ads.ref && xe::DMAStorage::page(ads,1)==0x402000);
    delete static_cast<xe::DMAStorage *>(ads.ref);
    for (auto f:{OK,Split,Overflow}) {
        fail=f;
        using S=xe::DMAStorage;
        auto b=S::allocate(12288,xe::CacheMode::Inhibit,true);
        assert(bool(b.ref)==(f==OK));
        if (b.ref) {
            assert(S::page(b,0)==0x400000 && S::page(b,1)==0x800000 &&
                   S::page(b,2)==0x801000 && !S::page(b,3));
            delete static_cast<S *>(b.ref);
        }
        assert(!alive && !bound);
    }
    fail=OK;
    coexistence();
    ordering();
    for (int i=0;i<=Unstable;++i) {
        fail=Failure(i);
        reads=0;
        IOPCIDevice pci;
        assert(start(pci)==(fail==OK));
        assert(!pci.opened && !pci.cmd && !alive && !bound);
    }
    fail=OK;
    IOPCIDevice pci;
    pci.cmd=7;
    msix=true;
    assert(start(pci) && pci.cmd==7 && !pci.opened && !alive && !bound && calls==2);
    for (unsigned state=1;state<=3;state++) {
        IOPCIDevice cold;
        cold.pm=0x8100|state;
        elapsed=0;
        assert(start(cold) && elapsed==10 && cold.writes==1 && cold.pm==0x8100);
        assert(!cold.opened && !cold.cmd && !alive && !bound);
    }
    IOPCIDevice stuck;
    stuck.pm=0x8103;
    stuck.stuck=true;
    elapsed=0;
    xe::GraphicsSnapshot diag;
    IOService client;
    xe::PCIBinding binding;
    diag.mark(xe::Diagnostic::PCI);
    assert(!binding.probe(&stuck,&client,diag.pci) && elapsed==10);
    assert(!stuck.opened && !stuck.cmd && !alive);
    diag.fail();
    std::map<std::string,uint64_t> fields;
    auto capture=[&](const char *key,uint64_t v){ assert(fields.emplace(key,v).second); };
    diag.fields(capture);
    using Snapshot=std::map<std::string,uint64_t>;
    assert(std::string(diag.name)=="XeGraphicsDiag");
    const Snapshot failedPCI{
        {"step",2},{"failure",2},{"pci_command",0xffff},{"pci_pmcsr_before",0x8103},
        {"pci_pmcsr",0x8103},{"gmd_id",0},{"fw_gt0_ok",0},{"fw_gt1_ok",0},
        {"sleep_d3hot_count",0},{"wake_d0_count",0},{"pm_error",0},
        {"compositor_faults",0},{"compositor_recoveries",0},{"compositor_rebuilds",0},
        {"context_capacity",0},{"contexts_active",0},{"compositor_guc_id",0},{"contexts_quarantined",0},
        {"contexts_banned",0},{"contexts_restored",0},{"contexts_refused",0},{"context_submissions",0},
        {"context_doorbells",0},{"context_timeouts",0},
        {"fault_action",0},{"fault_extra",0},{"fault_reg",0},{"fault_ipehr",0},{"fault_va",0},
        {"irq_reg",0},{"irq_value",0},{"ggtt_base",0},{"ggtt_valid_present",0},{"ggtt_invalid_high",0},
        {"wopcm_size",0},{"wopcm_offset",0},{"guc_status",0},
        {"media_wopcm_size",0},{"media_wopcm_offset",0},{"media_guc_status",0},
        {"guc_stage",0},{"ggtt_ok",0},{"irq_mode",0},{"wake_count",0}};
    assert(fields==failedPCI);
    // Serializer contract. Use distinct nonzero values for the populated fields.
    fields.clear();
    diag.mark(xe::Diagnostic::Online);
    diag.pci={0x8103,0x8100,7};
    diag.gmd=0x12345678;
    diag.fw[0]=diag.fw[1]=diag.ggtt=true;
    diag.ggttBase=0x400000; diag.invalidHigh=9211;
    diag.gt[0]={0x7f3001,0x4001,0xf000};
    diag.gt[1]={0x6f7001,0x100003,0x1234};
    diag.guc=3;
    diag.irq=2; diag.route={0x190008,0x80000000};
    diag.wakes=5;
    diag.faultAction=0x90006000; diag.faultExtra=1; diag.faultReg=2; diag.faultIpehr=3; diag.faultVA=0xabcd00001000;
    diag.capacity=32; diag.active=3; diag.displayID=4; diag.quarantined=1; diag.banned=2;
    diag.restored=5; diag.rejected=7; diag.submissions=8000; diag.bells=9000; diag.timeouts=9;
    diag.faults=6; diag.recovered=4; diag.rebuilt=1;
    diag.fields(capture);
    const Snapshot online{
        {"step",9},{"failure",0},{"pci_command",7},{"pci_pmcsr_before",0x8103},
        {"pci_pmcsr",0x8100},{"gmd_id",0x12345678},{"fw_gt0_ok",1},{"fw_gt1_ok",1},
        {"sleep_d3hot_count",0},{"wake_d0_count",0},{"pm_error",0},
        {"compositor_faults",6},{"compositor_recoveries",4},{"compositor_rebuilds",1},
        {"context_capacity",32},{"contexts_active",3},{"compositor_guc_id",4},{"contexts_quarantined",1},
        {"contexts_banned",2},{"contexts_restored",5},{"contexts_refused",7},{"context_submissions",8000},
        {"context_doorbells",9000},{"context_timeouts",9},
        {"fault_action",0x90006000},{"fault_extra",1},{"fault_reg",2},{"fault_ipehr",3},{"fault_va",0xabcd00001000},
        {"irq_reg",0x190008},{"irq_value",0x80000000},
        {"ggtt_base",0x400000},{"ggtt_valid_present",0},{"ggtt_invalid_high",9211},
        {"wopcm_size",0x7f3001},{"wopcm_offset",0x4001},{"guc_status",0xf000},
        {"media_wopcm_size",0x6f7001},{"media_wopcm_offset",0x100003},{"media_guc_status",0x1234},
        {"guc_stage",3},{"ggtt_ok",1},{"irq_mode",2},{"wake_count",5}};
    assert(fields==online);
    fields.clear();
    xe::FrameSnapshot fb;
    fb.commits=3; fb.failures=2; fb.rollbacks=1; fb.timeouts=4; fb.blocks=5; fb.requested=1;
    assert(std::string(fb.name)=="XeFramebufferDiag");
    fb.mark(xe::Diagnostic::Online);
    fb.bound=fb.vbl=fb.active=fb.streamConfigured=true;
    fb.raw={0xc0000000,0x8a100006,0x82100008,0x100000,0x3a7400b4,0x100000,
            (1919u<<16)|2879,0,0,(3249u<<16)|2879,(2047u<<16)|1919,0x20};
    fb.firstPte=0x800003;
    fb.bpc=10;
    fb.mode=2;
    fb.depth=1;
    fb.format=0x52473130;
    fb.refresh=60;
    fb.tileBase=0x4000000;
    fb.edidBlocks=2;
    fb.lastSelector=0x989;
    fb.changes=1ull<<33;
    fb.elapsed=123456;
    fb.brightness=731;
    fb.fields(capture);
    Snapshot expected{
        {"step",9},{"failure",0},{"graphics_bound",1},{"gop_base_hi",0},
        {"gop_base_lo",0x100000},{"gop_width",2880},{"gop_height",1920},{"gop_stride",11520},
        {"gop_reject_reason",0},{"gop_stride_raw",0x3a7400b4},{"gop_dpa",0x800000},{"gop_conf",0xc0000000},{"gop_ddi",0x8a100006},
        {"gop_ctl",0x82100008},{"gop_misc",0x20},{"gop_h",(3249u<<16)|2879},{"gop_v",(2047u<<16)|1919},
        {"gop_surf",0x100000},{"gop_live",0x100000},{"gop_size",(1919u<<16)|2879},{"gop_pos",0},{"gop_offset",0},
        {"bpc",10},{"mode_id",2},{"depth_index",1},{"pixel_format",0x52473130},
        {"refresh_hz",60},{"tile4_base",0x4000000},{"edid_blocks",2},{"agdc_selector",0x989},
        {"agdc_result",0},{"agdc_stream_configured",1},{"agdc_port",1},{"link_bpc",10},
        {"rgb444",1},{"mode_switch_count",8589934592ull},{"mode_switch_ns",123456},
        {"display_queued",0},{"display_retired",0},{"linear_retired",0},
        {"flip_drains",0},{"flip_cancellations",0},{"wake_first_frames",0},{"flip_pending",0},
        {"color_commits",3},{"color_readback_failures",2},{"color_rollbacks",1},
        {"psr2_exit_timeouts",4},{"fbc_blocks",5},{"psr2_requested",1},
        {"mode_error",0},{"brightness_1024",731},{"vbl_enabled",1},{"pipe_active",1}};
    assert(fields==expected);
    fields.clear();
    fb.mark(xe::Diagnostic::Resume);
    fb.fail();
    fb.active=fb.streamConfigured=false;
    fb.tileBase=0;
    fb.error=5;
    fb.streamResult=7;
    fb.fields(capture);
    expected.at("step")=expected.at("failure")=11;
    for (auto key:{"pipe_active","rgb444","link_bpc","agdc_stream_configured","tile4_base"})
        expected.at(key)=0;
    expected.at("mode_error")=5;
    expected.at("agdc_result")=7;
    assert(fields==expected);
    puts("Diagnostic serializers: 28/28 graphics + 54/54 framebuffer, online and failure");
    assert(xe::validBAR(0x1000000,4096,1<<24,false));
    assert(!xe::validBAR(0x1000000,0,1<<24,false));
    assert(!xe::validBAR(0x1000000,4096,1<<23,false));
    assert(!xe::validBAR(0x10001000,4096,1<<28,true));
    assert(!xe::validBAR(0x10000000,4097,1<<28,true));
    assert(!xe::validBAR(0x10000000,4096,1<<24,true));
    puts("PCI D1/D2/D3hot W1C + stuck D3, BARs, GOP/DMA/MSI-X/MSI and diagnostic fields passed");
}
