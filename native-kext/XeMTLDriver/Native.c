// SPDX-License-Identifier: MIT
#include "Native.h"
#include "../XeGraphics/core/Cache.h"
#include <IOKit/OSMessageNotification.h>
#include <string.h>
#include <mach/mach.h>
#include <time.h>

_Static_assert(sizeof(XeNewResource)==0x68 && offsetof(XeNewResource,kind)==0x20 &&
    offsetof(XeNewResource,va)==0x30 && offsetof(XeNewResource,size)==0x50 &&
    offsetof(XeNewResource,allocation)==0x58,"25G342 new_resource");
_Static_assert(sizeof(XeResourceReply)==0x58 && offsetof(XeResourceReply,ro)==0x10 &&
    offsetof(XeResourceReply,span)==0x50,"25G342 return data");
enum { Plane=256*256*4, Vector=4096*4, Ref=0x58454d31 };
static const uint32_t linear[]={
    0x50500014,0x24003ff,0,0x1000100,0x2100000,0,0x80000000,0,0x24003ff,
    0x1100000,0,0x80000000,0,0,0,0,0x203fc0ff,0,0xb,0x203fc0ff,0,0xb,
    0x13004003,0xfe4008,0,0x3456789a,0xc0ffee12,XeMIEnd
};

// Per calling thread and per image. A new probe must not read past an old bundle's trace.
static __thread XeNativeTrace trace;
const XeNativeTrace *xeNativeLastTrace(void) { return &trace; }
const XeNativeTrace *xeNativeLastTraceV2(void) { return &trace; }

_Static_assert(sizeof(mach_msg_header_t)==24 && sizeof(struct OSNotificationHeader64)==72 &&
               kIOAsyncCalloutRefconIndex==2 && sizeof(IOReturn)==4,"25G342 x86_64 async ABI");
kern_return_t xeNativeWait(mach_port_t wake,unsigned ms) {
    uint64_t end=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)+ms*1000000ull;
    for (unsigned i=0;i<2;++i) {
        trace.wait=(XeWaitTrace){.index=i};
        XeWaitTrace *w=&trace.wait;
        union { mach_msg_header_t h; unsigned char data[512]; } msg={0};
        uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now>=end) return kIOReturnTimeout;
        kern_return_t kr=mach_msg(&msg.h,MACH_RCV_MSG|MACH_RCV_TIMEOUT,0,sizeof(msg),wake,
            (mach_msg_timeout_t)((end-now+999999)/1000000),MACH_PORT_NULL);
        if (kr) return kr;
        size_t off=sizeof(msg.h)+sizeof(struct OSNotificationHeader64);
        struct OSNotificationHeader64 header;
        uint64_t args[7];
        // XNU _sendAsyncResult64 +0x134: 8 bytes of kernel port expansion
        // disappear on copyout. User offsets are 24, 96, 100 (packed args).
        size_t payload=sizeof(w->result)+sizeof(args);
        w->messageID=msg.h.msgh_id;
        w->messageSize=msg.h.msgh_size;
        if ((msg.h.msgh_bits&MACH_MSGH_BITS_COMPLEX) || w->messageSize<off) return kIOReturnBadMessageID;
        memcpy(&header,msg.data+sizeof(msg.h),sizeof(header));
        w->headerSize=header.size;
        w->headerType=header.type;
        w->ref=header.reference[kIOAsyncCalloutRefconIndex];
        if (w->messageSize<off+payload) return kIOReturnBadMessageID;
        memcpy(&w->result,msg.data+off,sizeof(w->result));
        memcpy(args,msg.data+off+sizeof(w->result),sizeof(args));
        w->arg0=args[0]; w->arg1=args[1]; w->arg6=args[6];
        if (w->messageID!=kOSNotificationMessageID ||
            (w->messageSize!=off+payload && w->messageSize!=off+payload+4)) return kIOReturnBadMessageID;
        if (w->headerSize!=payload || (w->headerType&kIOKitNoticationTypeMask)!=kIOAsyncCompletionNotificationType ||
            w->ref!=Ref || w->result || w->arg6 || w->arg0!=(i ? XeCompleted:XeScheduled) || w->arg1)
            return kIOReturnIOError;
    }
    return KERN_SUCCESS;
}

static kern_return_t allocate(const XeIO *io,io_connect_t shared,uint64_t va,unsigned size,
                              uint32_t *id,void **ptr) {
    XeNewResource args={.kind=1,.va=va,.span=size,.size=size,.allocation=size};
    XeResourceReply reply={0};
    size_t n=sizeof(reply);
    kern_return_t kr=io->call(shared,0,NULL,0,&args,sizeof(args),NULL,NULL,&reply,&n);
    trace.returnedVA=reply.va;
    trace.replyLength=n;
    if (kr) return kr;
    if (n!=sizeof(reply) || reply.va!=va || reply.span!=size || !reply.cpu ||
        (reply.cpu&4095) || reply.cpu>UINTPTR_MAX-size || !reply.ro ||
        (reply.ro&3) || reply.ro>UINTPTR_MAX-0x108) return kIOReturnBadArgument;
    // 21335 writes the task namespace ID to clientSharedRO+0x100.
    // reply+0x30 is the global object identity, never a deletion handle.
    memcpy(id,(const void *)(uintptr_t)(reply.ro+0x100),sizeof(*id));
    trace.id=*id;
    *ptr=(void *)(uintptr_t)reply.cpu;
    return *id ? KERN_SUCCESS:kIOReturnBadArgument;
}
static void fill(enum XeStage stage,void **p,const XeWork *work) {
    memset(p[0],0,4096);
    if (stage==XeCopyStage) {
        for (unsigned i=0;i<Plane;++i) ((uint8_t *)p[1])[i]=(uint8_t)(i*37+(i>>8));
        memset(p[2],0xa5,Plane);
    } else if (stage==XeComputeStage) {
        for (unsigned i=0;i<4096;++i) {
            ((float *)p[1])[i]=i*.25f;
            ((float *)p[2])[i]=(i%73)*2.f;
            ((float *)p[3])[i]=-1;
        }
        memcpy(p[4],work->code,4096);
    } else if (stage==XeRenderStage) {
        for (unsigned i=0;i<65536;++i) ((uint32_t *)p[1])[i]=0xdeadbeef;
        memcpy(p[2],work->code,12288);
    }
}
static kern_return_t check(enum XeStage stage,void **p,XeResult *out) {
    if (stage==XeTimestamp) return KERN_SUCCESS;
    if (((volatile uint64_t *)p[0])[1]!=0xc0ffee123456789aull) return kIOReturnNotReady;
    if (stage==XeCopyStage) {
        out->expected=Plane;
        for (unsigned i=0;i<Plane;++i)
            out->checked+=((uint8_t *)p[2])[i]==(uint8_t)(i*37+(i>>8));
    } else if (stage==XeComputeStage) {
        out->expected=4096;
        for (unsigned i=0;i<4096;++i)
            out->checked+=((float *)p[3])[i]==i*.25f+(i%73)*2.f;
    } else {
        out->expected=65536;
        for (int y=0;y<256;++y) for (int x=0;x<256;++x) {
            int dx=2*x+1-128,dy=319-2*y;
            uint32_t green=((2*x+1)*255+256)/512;
            uint32_t want=dx>0 && dy>0 && dx+2*dy<256 ? 0xffff0080u|(green<<8):0xdeadbeef;
            out->checked+=((uint32_t *)p[1])[y*256+x]==want;
        }
    }
    return out->expected==out->checked ? KERN_SUCCESS:kIOReturnIOError;
}
static void record(kern_return_t *status,kern_return_t err) {
    if (!*status && err) { trace.step="cleanup"; *status=err; }
}
kern_return_t xeNativeTransaction(const XeNativeIO *native,io_service_t service,enum XeStage stage,
                                  const XeWork *work,XeResult *out,mach_port_t wake) {
    trace=(XeNativeTrace){.step="open"};
    if (!native || !out || !service || (unsigned)stage>XeRenderStage ||
        (stage && !MACH_PORT_VALID(wake)) || (stage>=XeComputeStage && !work)) return kIOReturnBadArgument;
    const XeIO *io=&native->io;
    *out=(XeResult){0};
    io_connect_t port[3]={};
    const unsigned types[]={5,6,8};
    XeChannel ch={.wake=wake};
    uint32_t ids[5]={};
    void *p[5]={};
    unsigned count=stage==XeTimestamp ? 1:stage==XeComputeStage ? 5:3;
    uint64_t va[]={0xfe4000,0x1100000,stage==XeRenderStage ? 0xfe1000:0x2100000,0x3100000,0xfe1000};
    unsigned bytes[]={4096,stage==XeComputeStage ? Vector:Plane,
                      stage==XeRenderStage ? 12288:stage==XeComputeStage ? Vector:Plane,Vector,4096};
    kern_return_t kr=0;
    for (unsigned i=0;i<3 && !kr;++i) {
        trace.index=types[i];
        kr=io->open(service,mach_task_self(),types[i],port+i);
        if (!kr && !MACH_PORT_VALID(port[i])) kr=kIOReturnNotOpen;
        if (!kr) ++out->identity.opened;
    }
    for (unsigned i=0;i<2 && !kr;++i) {
        trace=(XeNativeTrace){.step="query",.index=i};
        size_t n=64;
        kr=io->call(port[0],i,NULL,0,NULL,0,NULL,NULL,i ? out->identity.name:out->identity.config,&n);
        trace.replyLength=n;
        if (!kr && n!=64) kr=kIOReturnUnderrun;
        if (!kr) ++out->identity.queried;
    }
    if (!kr && memcmp(out->identity.name,"XeGraphics",11)) kr=kIOReturnUnsupported;
    if (!stage || kr) goto done;
    trace=(XeNativeTrace){.step="attach"};
    kr=native->attach(port[2],port[1]);
    for (unsigned j=0;j<count && !kr;++j) {
        trace=(XeNativeTrace){.step="alloc",.index=j,.va=va[j]};
        kr=allocate(io,port[1],va[j],bytes[j],ids+j,p+j);
    }
    for (unsigned j=0;j<2 && !kr;++j) {
        trace=(XeNativeTrace){.step="shmem",.index=j};
        uint64_t page=4096;
        XeShmem *m=j ? &ch.second:&ch.memory;
        size_t n=sizeof(*m);
        kr=io->call(port[1],7,&page,1,NULL,0,NULL,NULL,m,&n);
        trace.replyLength=n;
        trace.id=m->id;
        if (!kr && (n!=sizeof(*m) || !m->address || m->bytes!=4096 || !m->id)) kr=kIOReturnBadArgument;
    }
    if (!kr) {
        trace=(XeNativeTrace){.step="notify"};
        uint64_t ref[kIOAsyncCalloutCount]={[kIOAsyncCalloutRefconIndex]=Ref};
        kr=io->notify(port[2],0,wake,ref,kIOAsyncCalloutCount,NULL,0,NULL,NULL);
    }
    XeSubmitArgs submit;
    if (!kr) {
        trace=(XeNativeTrace){.step="encode",.va=va[0],.id=ids[0]};
        fill(stage,p,work);
        if (stage==XeTimestamp) {
            XeSegment segment;
            kr=xeEncodeSegment(ids[0],&segment);
            if (!kr) kr=xeEncodeSubmit(&ch,&segment,&submit);
        } else {
            unsigned engine=stage==XeCopyStage ? XeMICopy:stage==XeComputeStage ? XeMICompute:XeMIRender;
            kr=xeEncodeInline(&ch,ids,count,&submit,engine,stage==XeCopyStage ? linear:work->words,
                              stage==XeCopyStage ? sizeof(linear)/4:work->count);
        }
    }
    if (!kr) {
        trace.step="submit";
        submit.item.opaque[0]=XeScheduled;
        submit.item.opaque[1]=XeCompleted;
        for (unsigned j=0;j<count;++j) xeFlushLines(p[j],bytes[j]);
        xeFlushFence();
        kr=io->call(port[2],1,NULL,0,&submit,sizeof(submit),NULL,NULL,NULL,NULL);
    }
    if (!kr) { trace.step="wait"; kr=native->wait(wake,2000); }
    if (!kr) {
        trace.step="check";
        if (stage!=XeTimestamp) {
            unsigned dst=stage==XeCopyStage ? 2:stage==XeComputeStage ? 3:1;
            xeFlushLines(p[0],64);
            xeFlushLines(p[dst],bytes[dst]);
            xeFlushFence();
        }
        kr=check(stage,p,out);
    }
done:
    if (out->identity.opened==3) record(&kr,io->close(port[2]));
    if (out->identity.opened>=2) {
        for (unsigned i=2;i;--i) {
            uint64_t id=i==2 ? ch.second.id:ch.memory.id;
            if (id) record(&kr,io->call(port[1],8,&id,1,NULL,0,NULL,NULL,NULL,NULL));
        }
        while (count) {
            uint64_t id=ids[--count];
            if (id) record(&kr,io->call(port[1],1,&id,1,NULL,0,NULL,NULL,NULL,NULL));
        }
        record(&kr,io->close(port[1]));
    }
    if (out->identity.opened) record(&kr,io->close(port[0]));
    return kr;
}
kern_return_t xeNativeRun(io_service_t service,enum XeStage stage,const XeWork *work,XeResult *out) {
    static const XeNativeIO native={{IOServiceOpen,IOConnectCallMethod,IOServiceClose,
        IOConnectCallAsyncScalarMethod},IOConnectAddClient,xeNativeWait};
    trace=(XeNativeTrace){.step="open"};
    if (!service || !IOObjectConformsTo(service,"XeGraphics")) return kIOReturnUnsupported;
    mach_port_t wake=MACH_PORT_NULL;
    kern_return_t kr=stage ? IOCreateReceivePort(kOSAsyncCompleteMessageID,&wake):0;
    if (!kr) kr=xeNativeTransaction(&native,service,stage,work,out,wake);
    if (wake) record(&kr,mach_port_mod_refs(mach_task_self(),wake,MACH_PORT_RIGHT_RECEIVE,-1));
    return kr;
}
