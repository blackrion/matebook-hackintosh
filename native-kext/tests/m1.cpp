// SPDX-License-Identifier: MIT
#include "Board.hpp"
#include "../XeGraphics/core/TaskRanges.hpp"
#include "../XeGraphics/core/FamilyList.hpp"
#include "../XeGraphics/core/Sealed.hpp"
#include "../XeGraphics/core/Stamp.hpp"
extern "C" {
#include "../XeMTLDriver/Native.h"
}
#include <mach/mach.h>
#include <IOKit/OSMessageNotification.h>

// Exercise the kext's actual wire/clear ordering, including retained partial
// binds. The initial reference belongs to the fixture, never to the command.
constexpr unsigned kIODMACommandOutputHost64=1, kIODirectionInOut=3;
struct IOMemoryDescriptor {
    unsigned refs=1, wires=0, bound=0;
    bool failWire=false, shortRead=false, failBind=false;
    void *data=nullptr;
    void retain() { ++refs; }
    void release() { assert(refs>1); --refs; }
    int prepare(unsigned dir) {
        assert(dir==kIODirectionInOut);
        if (failWire) return 1;
        ++wires;
        return 0;
    }
    unsigned readBytes(unsigned off,void *dst,unsigned n) {
        assert(wires && !off && n);
        memcpy(dst,data,n);
        return n-shortRead;
    }
    void complete(unsigned dir) {
        assert(dir==kIODirectionInOut && wires>bound);
        --wires;
    }
    bool balanced() const { return refs==1 && !wires && !bound; }
};
struct IODMACommand {
    enum { kMapped };
    IOMemoryDescriptor *memory=nullptr;
    struct Segment64 { UInt64 fIOVMAddr, fLength; };
    UInt64 base=0, cursor=0;
    int gen64IOVMSegments(UInt64 *offset,Segment64 *segment,UInt32 *count) {
        assert(memory && memory->wires && *count==1 && *offset==cursor);
        *segment={base+2*cursor,4096};
        cursor+=4096;
        *offset=cursor;
        return 0;
    }
    static IODMACommand *withSpecification(unsigned,unsigned,unsigned segment,int,unsigned,unsigned) {
        assert(segment==4096);
        return new IODMACommand;
    }
    int setMemoryDescriptor(IOMemoryDescriptor *d) {
        assert(!memory && d->wires>d->bound);
        memory=d;
        d->retain();
        ++d->bound;
        return d->failBind;
    }
    const IOMemoryDescriptor *getMemoryDescriptor() const { return memory; }
    void clearMemoryDescriptor() {
        assert(memory && memory->wires && memory->bound);
        --memory->bound;
        memory->release();
        memory=nullptr;
    }
    void release() { assert(!memory); delete this; }
};
#include "../XeGraphics/hw/WiredDMA.hpp"

namespace {
// Minimal IORangeAllocator model. Task::init retains both objects, it
// never clones the free list. A reservation alone cannot publish a PTE.
struct Range {
    enum { kLocking=1 };
    unsigned refs=1;
    uint64_t base=0, length=0;
    struct Span { uint64_t va, bytes; };
    std::vector<Span> used;
    static Range *withRange(unsigned end,unsigned align,unsigned capacity,unsigned flags) {
        assert(!end && align==4096 && capacity==16 && flags==kLocking);
        return new Range;
    }
    void release() { if (!--refs) delete this; }
    void deallocate(uint64_t start,uint64_t bytes) { base=start; length=bytes; }
    uint64_t getFreeCount() const {
        auto n=length;
        for (auto s:used) n-=s.bytes;
        return n;
    }
    bool reserve(uint64_t va,uint64_t bytes) {
        if (!bytes || va<base || bytes>length || va-base>length-bytes) return false;
        for (auto s:used) if (va<s.va+s.bytes && s.va<va+bytes) return false;
        used.push_back({va,bytes});
        return true;
    }
};
struct Task {
    Range *ranges[2]{};
    Task *init(Range **source) {
        for (unsigned i=0;i<2;++i) { ranges[i]=source[i]; ++ranges[i]->refs; }
        return this;
    }
    ~Task() { for (auto r:ranges) if (r) r->release(); }
};
struct Allocation {
    XeNewResource arg{};
    uint32_t ro[66]{};
    void *data=nullptr;
    std::vector<uint8_t> image;
    Resource resource;
    uint64_t dma=0;
    IOMemoryDescriptor user{}, copy{};
    IODMACommand *pinned=nullptr;
    Pages pages() {
        return {this,[](void *ctx,unsigned bytes) {
                    auto &b=*static_cast<Allocation *>(ctx);
                    b.pinned=WiredDMA::bind(b.image.empty() ? &b.user:&b.copy,bytes);
                    return b.pinned!=nullptr;
                },[](void *ctx,unsigned off) {
                    auto &b=*static_cast<Allocation *>(ctx);
                    assert(b.pinned && b.pinned->memory->wires);
                    b.pinned->base=b.dma;
                    return WiredDMA::page(b.pinned,off);
                },[](void *ctx) {
                    auto &b=*static_cast<Allocation *>(ctx);
                    WiredDMA::drop(b.pinned);
                    assert(b.user.balanced() && b.copy.balanced());
                }};
    }
};
struct Driver {
    Board &board;
    Graphics &gpu;
    AddressSpace &space;
    XeStage stage;
    Task task{};
    Range **legacyRanges=nullptr;
    Allocation buffers[5]{};
    alignas(8) uint8_t pages[2][4096]{};
    unsigned created=0,shmem=0,opened=0,wakes=0;
    bool linked=false,notified=false,corrupt=false;
    StampBank bank{};
    bool inheritedParser=false;
    unsigned queueError=0, listReleases=0;
    struct List {
        Driver *owner=nullptr;
        Allocation *slots[8]{};
        bool initWithSharedResourceList(Driver *shared,const XeSegmentResourceList *header,uint8_t *shmem) {
            owner=shared;
            assert(shmem==owner->pages[1] && reinterpret_cast<const uint8_t *>(header)==shmem+16);
            if (header->groups!=1 || header->resources!=header->used || header->used>6) return false;
            for (unsigned i=0;i<header->used;++i) {
                unsigned index=header->ids[i]-11;
                if (index>=owner->created) return false;
                slots[i]=owner->buffers+index;
            }
            return true;
        }
        void release() { ++owner->listReleases; delete this; }
    };
    uint32_t *stamps() { return static_cast<uint32_t *>(board.boot.stamps().cpu); }
    static uint64_t stageJob(void *,uint64_t root,uint64_t token) { return root && token; }
    bool submit(const void *args,size_t size) {
        assert(linked && notified && xeValidSubmit(args,size,51,52));
        auto block=reinterpret_cast<XeBatchBlock *>(pages[1]);
        assert(block->count==1 && block->groups==1 && block->resources==created);
        // Boot #12 inherited 45e7a -> 45e72. A null list sets queue+610
        // at 463cb/463e6 while selector 1 still reports success.
        auto header=reinterpret_cast<XeSegmentResourceList *>(pages[1]+16);
        auto parsed=inheritedParser ? nullptr:parseFamilyList<List>(this,header,pages[1]);
        if (!parsed) { queueError=9; return true; }
        Allocation *list[XeMaxResources]{};
        assert(unpackFamilyList(parsed->slots,8,list)==created);
        for (unsigned i=0;i<created;++i) assert(list[i]==buffers+i);
        parsed->slots[7]=parsed->slots[0];
        assert(!unpackFamilyList(parsed->slots,8,list));
        parsed->release();
        assert(listReleases==1);
        AddressSpace::Resident resident[5]{};
        for (unsigned i=0;i<created;++i) {
            auto &b=*list[i];
            auto va=b.arg.va;
            assert(!b.pinned && !space.entry(va) && !b.resource.prepared(va));
            sealed::Proof proof{};
            b.dma=0x4000000ull+i*0x200000;
            if (sealed::reserved(va)) {
                auto src=static_cast<uint8_t *>(b.data);
                b.user.data=src;
                b.image.resize(b.arg.size);
                b.copy.data=b.image.data();
                assert(WiredDMA::snapshot(&b.user,b.copy.data,unsigned(b.arg.size)) && b.user.balanced());
                if (corrupt) b.image.back()^=1;
                proof=sealed::verify(va,b.image.data(),unsigned(b.image.size()));
                if (!proof.mask) { assert(corrupt); return false; }
                src[0]^=1;
                assert(!sealed::verify(va,src,unsigned(b.arg.size)).mask);
                assert(sealed::verify(va,b.image.data(),unsigned(b.arg.size)).mask==proof.mask);
                b.dma+=0x100000;
            }
            assert(b.resource.prepare(space,&b,va,unsigned(b.arg.size),b.pages(),proof.kind,proof.mask));
            // Resource::prepare pins before the parent's commit_pte (527fc).
            assert(b.pinned && b.resource.prepared(va)==&b);
            assert(b.pinned->memory==(proof.mask ? &b.copy:&b.user));
            assert(b.pinned->memory->wires==1 && (!proof.mask || b.user.balanced()));
            assert(b.pinned->cursor==b.arg.size);
            for (unsigned off=0;off<b.arg.size;off+=4096)
                assert(space.entry(va+off)==((b.dma+2*off)|(proof.mask ? 0x19u:0x1bu)));
            if (proof.mask) {
                b.pinned->cursor=0;
                uint32_t alias=0;
                assert(!space.importPages(0x9000000,page,&b,b.pages().page,alias));
            }
            resident[i]={b.resource.handle(&b),&b,b.resource.profileMask()};
        }
        space.familyStamp=stamps()[0]+1;
        bool ok=stage==XeTimestamp ?
            space.dispatch(gpu,resident[0].id,pages[0],block->end,nullptr,stageJob):
            space.dispatchBatch(gpu,resident,created,pages[0],block->end,nullptr,stageJob);
        assert(ok && space.inFlight());
        auto &slot=gpu.clients->slots[space.lane];
        assert(slot.kind==(stage==XeComputeStage ? Contexts::Compute:stage==XeCopyStage ? Contexts::Copy:Contexts::Render));
        auto ring=static_cast<uint32_t *>(board.allocs[11].cpu)+page/2+space.lane*Contexts::stride/4;
        assert(ring[0]==0x04000001 && ring[8]==0x02800101 && slot.family);
        if (slot.kind==Contexts::Render) assert(ring[1]==0x11000001 && ring[2]==0x7004 && ring[3]==0x08000800);
        else assert(!ring[1]);
        if (stage==XeCopyStage) assert(ring[9]==0x13044002 && (ring[10]&7)==4 && ring[13]==0x02800100);
        else assert(ring[10]==(stage==XeComputeStage ? 0x20344c0cu:0x20344c1cu));
        if (stage!=XeTimestamp) {
            assert(ring[16]==0x18800101 && ring[17]==0xfe0000 && !ring[18]);
            // Walk the DMA bytes from PDP0 without using PPGTT::entry.
            auto regs=ring+(ringBytes+page)/4;
            auto root=(uint64_t(regs[0x31])<<32)|regs[0x33];
            assert(root==(space.root()|0x1b));
            auto base=reinterpret_cast<const uint8_t *>(&space);
            uint64_t pa=space.root();
            for (int level=3;level>=0;--level) {
                auto table=level==3 ? reinterpret_cast<const uint64_t *>(base):nullptr;
                if (level<3) for (auto &p:board.tables) if (p.pa==pa) table=static_cast<const uint64_t *>(p.cpu);
                assert(table);
                auto entry=table[(uint64_t(ring[17])>>(12+9*level))&511];
                assert((entry&4095)==(level ? 0x1b:0x19));
                pa=entry&~4095ull;
            }
            assert(pa==space.root()+page);
            auto commands=reinterpret_cast<const uint32_t *>(base+(pa-space.root()));
            unsigned bytes=block->end-16;
            assert(!memcmp(commands,pages[0]+16,bytes) && commands[bytes/4-1]==XeMIEnd);
            memset(pages[0],0,block->end);
            assert(commands[0] && commands[bytes/4-1]==XeMIEnd);
        } else assert(!space.entry(0xfe0000));
        for (unsigned i=0;i<created;++i) assert(buffers[i].resource.complete(buffers+i) && buffers[i].pinned);
        return true;
    }
    void retire() {
        assert(!wakes && space.complete(gpu,space.inFlight()) && !space.entry(0xfe0000));
        assert(bank.advance(0,stamps()[0]) && !bank.advance(0,stamps()[0]));
        for (unsigned i=0;i<created;++i) {
            buffers[i].resource.reap();
            assert(!buffers[i].pinned);
        }
        ++wakes;
    }
    void execute() {
        // Software oracle for data effects, not a GPU ISA emulator.
        auto data=[&](unsigned i){return buffers[i].data;};
        if (stage==XeCopyStage) memcpy(data(2),data(1),262144);
        if (stage==XeComputeStage) for (unsigned i=0;i<4096;++i)
            static_cast<float *>(data(3))[i]=static_cast<float *>(data(1))[i]+static_cast<float *>(data(2))[i];
        if (stage==XeRenderStage) for (int y=96;y<160;++y) for (int x=64;x<64+2*(y-96)+1;++x)
            static_cast<uint32_t *>(data(1))[y*256+x]=0xffff0080u|(unsigned((x+.5)*255/256+.5)<<8);
        if (stage!=XeTimestamp) static_cast<uint64_t *>(data(0))[1]=0xc0ffee123456789aull;
        if (stage==XeTimestamp) {
            auto &time=stamps()[Contexts::stamp(space.lane)/4+4];
            assert(time==42);
            time=UINT32_MAX;
            assert(!space.complete(gpu,space.inFlight()));
            time=42;
        }
        auto &reg=board.regs;
        reg[0x190008]|=1; reg[0x190010]=reg[0x190018]=1;
        reg[0x190060]=0x80000001|((stage==XeCopyStage ? 3:stage==XeComputeStage ? 5:0)<<16);
        Events events{};
        events.receiver=this;
        events.clients=[](void *p,unsigned mask){
            auto d=static_cast<Driver *>(p);
            auto &slot=d->gpu.clients->slots[d->space.lane];
            assert(mask==Contexts::irqMask(slot.kind));
            auto &stamp=d->stamps()[Contexts::stamp(d->space.lane)/4+1];
            assert(stamp==slot.family);
            --stamp;
            assert(!d->space.complete(d->gpu,d->space.inFlight()));
            ++stamp;
            d->retire();
        };
        assert(interrupt(board.mmio(),gpu,space,events) && wakes==1);
    }
};
static Driver *driver;
static mach_port_t wakePort;
struct Notification {
    unsigned cookie,status=0;
    uint64_t ref=0x58454d31,arg1=0;
    IOReturn result=0;
    unsigned size=160,headerSize=60,type=150;
    int id=53;
};
static void sendNotification(Notification n) {
    alignas(8) unsigned char bytes[160]{};
    auto h=reinterpret_cast<mach_msg_header_t *>(bytes);
    h->msgh_bits=MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND,0);
    h->msgh_remote_port=wakePort;
    h->msgh_size=n.size;
    h->msgh_id=n.id;
    // Independent wire offsets from XNU. Nonzero timing words catch a shifted decoder.
    memcpy(bytes+24,&n.headerSize,4);
    memcpy(bytes+28,&n.type,4);
    memcpy(bytes+48,&n.ref,8);
    memcpy(bytes+96,&n.result,4);
    uint64_t args[]={n.cookie,n.arg1,0x100000002,1,0x300000004,3,n.status};
    memcpy(bytes+100,args,sizeof(args));
    assert(!mach_msg(h,MACH_SEND_MSG|MACH_SEND_TIMEOUT,n.size,0,MACH_PORT_NULL,100,MACH_PORT_NULL));
}
static void message(unsigned cookie,unsigned status=0) {
    sendNotification({cookie,status});
}
static kern_return_t openPort(io_service_t s,task_port_t task,uint32_t type,io_connect_t *port) {
    assert(s==9 && task==mach_task_self() && unsigned("568"[driver->opened]-'0')==type);
    if (type!=8) assert(driver->space.open(type));
    if (type==6) {
        if (driver->legacyRanges) driver->task.init(driver->legacyRanges);
        else assert(newUserTask<Range>([](Range **r){ return driver->task.init(r); }));
    }
    ++driver->opened;
    *port=type;
    return 0;
}
static kern_return_t closePort(io_connect_t port) {
    auto &d=*driver;
    assert(d.opened);
    --d.opened;
    assert(unsigned("568"[d.opened]-'0')==port);
    if (port==6) {
        assert(!d.created && !d.shmem && d.space.close(d.gpu));
        for (auto &b:d.buffers) {
            assert(b.resource.close(d.space,d.gpu) && !b.pinned);
            assert(b.user.balanced() && b.copy.balanced());
            free(b.data);
        }
    }
    return 0;
}
static kern_return_t method(mach_port_t port,uint32_t sel,const uint64_t *in,uint32_t n,
    const void *data,size_t size,uint64_t *,uint32_t *,void *out,size_t *bytes) {
    auto &d=*driver;
    assert(implemented(port,sel) && accepts(route(port,sel),n,unsigned(size),bytes ? unsigned(*bytes):0,false));
    if (port==5) {
        if (sel) memcpy(out,"XeGraphics",11);
    } else if (port==8) {
        if (!d.submit(data,size)) return kIOReturnBadArgument;
    } else if (!sel) {
        assert(bytes && size==104 && *bytes==88 && d.created<5);
        assert(d.linked && !d.shmem && !d.notified);
        auto &b=d.buffers[d.created];
        b.arg=*static_cast<const XeNewResource *>(data);
        assert(!b.arg.type && b.arg.kind==1 && b.arg.size==b.arg.span && b.arg.allocation==b.arg.span);
        assert(!b.arg.flags && !b.arg.options && !b.arg.client && !b.arg.parent);
        assert(!b.pinned && !d.space.entry(b.arg.va));
        // 2c115 -> 26bac -> 2446 -> 525dd -> 3933d. On failure the
        // family discards the object and returns 2c1e9 without a handle.
        auto range=d.task.ranges[0];
        if (!range->reserve(b.arg.va,b.arg.span)) return kIOReturnError;
        assert(!range->reserve(b.arg.va,4096));
        ++d.created;
        assert(!posix_memalign(&b.data,4096,b.arg.size));
        b.ro[64]=10+d.created;
        auto &r=*static_cast<XeResourceReply *>(out);
        r.cpu=uintptr_t(b.data); r.ro=uintptr_t(b.ro); r.va=b.arg.va; r.span=b.arg.span;
    } else if (sel==1) {
        assert(*in==10+d.created && d.opened==2);
        --d.created;
    } else if (sel==7) {
        if (!in || n!=1 || !out || !bytes || *bytes!=sizeof(XeShmem)) return kIOReturnBadArgument;
        assert(d.linked && d.created && !d.notified && d.shmem<2 && *in==4096);
        *static_cast<XeShmem *>(out)={uintptr_t(d.pages[d.shmem]),4096,51+d.shmem};
        ++d.shmem;
    } else {
        assert(sel==8 && *in==50+d.shmem);
        --d.shmem;
    }
    return 0;
}
static kern_return_t notify(mach_port_t q,uint32_t sel,mach_port_t wake,uint64_t *refs,uint32_t n,
                             const uint64_t *,uint32_t,uint64_t *,uint32_t *) {
    assert(q==8 && !sel && wake==wakePort && n==3 && refs[2] && driver->linked);
    assert(driver->shmem==2 && !driver->notified && !refs[0] && !refs[1]);
    driver->notified=true;
    return 0;
}
static void verifyLinked() {
    for (unsigned i=0;i<4;++i) {
        auto src=sealed::linked[i];
        auto isa=sealed::verify(profile::code,src+4096,8192);
        auto table=sealed::verify(0xfe3000,src+12288,4096);
        auto pointers=sealed::verify(0xfe5000,src+16384,4096);
        unsigned mask=isa.mask & table.mask & pointers.mask;
        assert((mask&(4u<<i)) && table.kind==profile::State && pointers.kind==profile::State);
        XeInlineBatch packet{};
        packet.engine=i ? XeMIRender:XeMICompute;
        memcpy(packet.words,src,sizeof(packet.words));
        unsigned n=0;
        while (n<XeMaxWords && packet.words[n]!=XeMIEnd) ++n;
        assert(n<XeMaxWords);
        packet.bytes=20+n*4;
        assert(sealed::matches(mask,packet));
        packet.words[n-1]^=1;
        assert(!sealed::matches(mask,packet));
    }
}
static void scenario(Board &board,Graphics &gpu,XeHardwareOwner &owner) {
    XeNativeIO io={{openPort,method,closePort,notify},
        [](mach_port_t q,mach_port_t s)->kern_return_t { assert(q==8 && s==6); driver->linked=true; return 0; },
        [](mach_port_t wake,unsigned ms)->kern_return_t {
            assert(wake==wakePort && ms==2000);
            message(XeScheduled,driver->queueError);
            if (driver->queueError) return xeNativeWait(wake,ms);
            driver->execute();
            assert(driver->wakes==1);
            message(XeCompleted);
            return xeNativeWait(wake,ms);
        }};
    auto &as=*owner.clientSpace(1);
    // Keep a competing framebuffer-sized allocation alive across all five
    // stages. Boot #11 logged the conflict, not the identity of its owner.
    Task display;
    assert(newUserTask<Range>([&](Range **r){ return display.init(r); }));
    assert(display.ranges[0]->reserve(0x10000,2880*1920*4));
    assert(display.ranges[1]->reserve(0x80000000,4096));
    {
        Driver old{board,gpu,as,XeTimestamp};
        driver=&old;
        old.legacyRanges=display.ranges;
        XeResult result{};
        assert(xeNativeTransaction(&io,9,XeTimestamp,nullptr,&result,wakePort)==kIOReturnError);
        auto t=xeNativeLastTrace();
        assert(!strcmp(t->step,"alloc") && !t->index && !t->id && t->va==0xfe4000 && !t->returnedVA);
        assert(result.identity.opened==3 && result.identity.queried==2 && old.linked);
        assert(!old.created && !old.shmem && !old.notified && !old.wakes && !old.opened);
        assert(!as.inFlight() && as.tables()==1 && as.renew());
    }
    {
        Driver old{board,gpu,as,XeTimestamp};
        driver=&old;
        old.inheritedParser=true;
        XeResult result{};
        assert(xeNativeTransaction(&io,9,XeTimestamp,nullptr,&result,wakePort)==kIOReturnIOError);
        auto t=xeNativeLastTraceV2();
        assert(!strcmp(t->step,"wait") && t->va==0xfe4000 && t->id==11 && !t->replyLength);
        auto &w=t->wait;
        assert(!w.index && w.messageID==53 && w.messageSize==160 && w.headerSize==60 && w.headerType==150);
        assert(w.ref==0x58454d31 && !w.result && w.arg0==XeScheduled && !w.arg1 && w.arg6==9);
        assert(!old.opened && !old.wakes && !old.listReleases && !as.inFlight() && as.renew());
        auto header=reinterpret_cast<XeSegmentResourceList *>(old.pages[1]+16);
        assert(!parseFamilyList<Driver::List>(&old,header,old.pages[1]) && old.listReleases==1);
    }
    for (unsigned i=0;i<6;++i) {
        XeStage stage=XeStage(i==5 ? 3:i);
        Driver d{board,gpu,as,stage};
        driver=&d;
        assert(d.bank.start(d.stamps(),1));
        d.corrupt=i==5;
        XeWork w{};
        if (stage>=XeComputeStage) {
            bool render=stage==XeRenderStage;
            std::ifstream cmd(render?"build/triangle.dw":"build/vector.dw",std::ios::binary);
            cmd.read(reinterpret_cast<char *>(w.words),sizeof(w.words));
            w.count=unsigned(cmd.gcount())/4;
            std::ifstream image(render?"build/triangle.state":"build/vector.state",std::ios::binary);
            assert(image.read(reinterpret_cast<char *>(w.code),render ? 12288:4096));
        }
        XeResult result{};
        auto kr=xeNativeTransaction(&io,9,stage,&w,&result,wakePort);
        assert(!strcmp(xeNativeLastTrace()->step,d.corrupt ? "submit":stage ? "check":"query"));
        assert(d.task.ranges[1]->reserve(0x80000000,4096));
        assert(kr==(d.corrupt ? kIOReturnBadArgument:0) && result.checked==result.expected);
        assert(d.wakes==(stage && !d.corrupt ? 1u:0u) && !d.opened && !as.inFlight() && as.tables()==1);
        assert(as.renew());
    }
    assert(board.registrations.size()==4 && board.deregistrations.size()==4);
    auto &bank=*gpu.clients;
    for (unsigned j=0;j<3;++j) {
        unsigned code=j ? 0x90006000u:0x90001008u;
        auto lane=bank.open(as.root(),Contexts::Compute,as.root());
        assert(lane>0 && bank.submit(lane,as.root(),1,nullptr,66));
        auto &ct=*static_cast<CTMemory *>(board.allocs[7].cpu);
        auto put=[&](uint32_t word) {
            ct.g2h[ct.rx.tail]=word;
            ct.rx.tail=(ct.rx.tail+1)&32767;
        };
        put(j==2 ? 3:2);
        put(code);
        put(Contexts::first+lane);
        if (j==2) put(1);
        assert(gpu.primaryIRQ() && bank.slots[lane].faulted && !bank.slots[0].faulted);
        assert(!bank.retire(lane,as.root(),1) && bank.revoke(lane,as.root(),true));
        assert(bank.slots[lane].state==Contexts::Banned && bank.revoke(lane,as.root(),false));
    }
    // Fail the second page, then model superclass rejection after successful
    // import. Both paths must unwind even if the caller never submits.
    constexpr uint64_t va=0xfe4000;
    Allocation b;
    b.dma=0x4000000;
    auto bad=b.pages();
    bad.page=[](void *p,unsigned off)->uint64_t { return off ? 0:static_cast<Allocation *>(p)->dma; };
    assert(as.open(5) && as.open(6));
    assert(!b.resource.prepare(as,&b,va,8192,bad) && !as.entry(va) && b.user.balanced());
    assert(b.resource.prepare(as,&b,va,4096,b.pages()));
    assert(b.resource.prepare(as,&b,va,4096,b.pages()) && b.user.wires==1);
    assert(b.resource.complete(&b) && b.user.wires==1);
    assert(b.resource.complete(&b) && !as.entry(va) && b.user.balanced());
    for (bool loseAck:{false,true}) {
        assert(b.resource.prepare(as,&b,va,4096,b.pages()));
        board.deferWrites=true;
        as.familyStamp=0;
        assert(as.submitPrepared(gpu,b.resource.handle(&b),nullptr,Driver::stageJob));
        assert(b.resource.complete(&b) && b.user.wires==1 && as.inFlight());
        if (loseAck) {
            board.lostAck=Contexts::first+as.lane;
            assert(!b.resource.close(as,gpu) && b.user.wires==1 && as.entry(va));
            assert(gpu.stop()); // verified GT reset parks the quarantined lane
        }
        assert(b.resource.close(as,gpu) && b.user.balanced() && !as.entry(va));
        if (!loseAck) assert(as.renew() && as.open(5) && as.open(6));
    }
    puts("M1 5/6/8 -> MI BCS0 CCS0 RCS0 -> IRQ -> wake, sealed copy, mutation and alias rejection passed");
}
}
static void wireFailures() {
    IOMemoryDescriptor user{}, copy{};
    unsigned src=42, dst=0;
    user.data=&src;
    user.failWire=true;
    assert(!WiredDMA::snapshot(&user,&dst,sizeof(dst)) && user.balanced());
    user.failWire=false;
    user.shortRead=true;
    assert(!WiredDMA::snapshot(&user,&dst,sizeof(dst)) && user.balanced());
    for (auto d:{&user,&copy}) {
        d->failWire=true;
        assert(!WiredDMA::bind(d,4096) && d->balanced());
        d->failWire=false;
        d->failBind=true;
        assert(!WiredDMA::bind(d,4096) && d->balanced());
        d->failBind=false;
        auto a=WiredDMA::bind(d,4096), b=WiredDMA::bind(d,4096);
        assert(a && b && d->wires==2);
        WiredDMA::drop(a);
        assert(d->wires==1 && d->bound==1);
        WiredDMA::drop(b);
        assert(d->balanced());
    }
}
int main() {
    wireFailures();
    assert(!IOCreateReceivePort(kOSAsyncCompleteMessageID,&wakePort));
    message(XeScheduled);
    assert(xeNativeWait(wakePort,5)!=KERN_SUCCESS);
    auto &w=xeNativeLastTrace()->wait;
    assert(w.index==1 && !w.messageSize && !w.arg0);
    message(XeScheduled);
    message(XeCompleted,0xe00002bd);
    assert(xeNativeWait(wakePort,100)==kIOReturnIOError);
    assert(w.index==1 && w.arg0==XeCompleted && w.arg6==0xe00002bd && !w.result);
    for (unsigned i=0;i<8;++i) {
        Notification n{XeScheduled};
        if (i==0) n.ref=0x10058454d31;
        if (i==1) n.arg1=1ull<<32;
        if (i==2) n.result=kIOReturnBadArgument;
        if (i==3) n.cookie=XeCompleted;
        if (i==4) n.headerSize=64;
        if (i==5) n.type=151;
        if (i==6) n.id=54;
        if (i==7) n.size=96;
        sendNotification(n);
        assert(xeNativeWait(wakePort,100)==(i>=6 ? kIOReturnBadMessageID:kIOReturnIOError));
        assert(!w.index && w.messageID==n.id && w.messageSize==n.size && w.ref==n.ref);
        assert(w.headerSize==n.headerSize && w.headerType==n.type && w.result==n.result);
        assert(w.arg0==(i==7 ? 0:n.cookie) && w.arg1==n.arg1 && !w.arg6);
    }
    verifyLinked();
    Board board;
    board.run(nullptr,scenario);
    assert(!mach_port_mod_refs(mach_task_self(),wakePort,MACH_PORT_RIGHT_RECEIVE,-1));
}
