// SPDX-License-Identifier: MIT
#include "../XeMTLDriver/Native.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *names[]={"handshake","mi","copy","compute","render"};
static const char *keys[]={"failure","contexts_active","contexts_quarantined","contexts_banned",
    "context_submissions","context_doorbells","context_timeouts","dispatch_faults","missed_irq",
    "fallback_wakeups","hang","reset","banned_clients",
    "scheduled","rcs0_irq","ccs0_irq","bcs0_irq"};
enum { Scheduled=13, Fields=sizeof(keys)/sizeof(*keys) };
typedef struct { int64_t values[Fields]; } Snapshot;

static int readSnapshot(io_service_t service,Snapshot *s) {
    CFTypeRef d=IORegistryEntryCreateCFProperty(service,CFSTR("XeGraphicsDiag"),NULL,0);
    CFTypeRef c=IORegistryEntryCreateCFProperty(service,CFSTR("XeCounters"),NULL,0);
    CFTypeRef m=IORegistryEntryCreateCFProperty(service,CFSTR("XeM1Counters"),NULL,0);
    int ok=m && CFGetTypeID(m)==CFDictionaryGetTypeID() && d && c && CFGetTypeID(d)==CFDictionaryGetTypeID() && CFGetTypeID(c)==CFDictionaryGetTypeID();
    for (unsigned i=0;ok && i<Fields;++i) {
        CFStringRef key=CFStringCreateWithCString(NULL,keys[i],kCFStringEncodingASCII);
        CFTypeRef n=key ? CFDictionaryGetValue(i<7 ? d:i<Scheduled ? c:m,key):NULL;
        ok=n && CFGetTypeID(n)==CFNumberGetTypeID() && CFNumberGetValue(n,kCFNumberSInt64Type,s->values+i);
        if (key) CFRelease(key);
    }
    if (d) CFRelease(d);
    if (c) CFRelease(c);
    if (m) CFRelease(m);
    return ok;
}

static int runStage(io_service_t service,enum XeStage stage) {
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    Snapshot before={},after={};
    XeResult out={};
    XeWork work={};
    if (!readSnapshot(service,&before)) { fputs("Missing XeGraphicsDiag/XeCounters\n",stderr); return 1; }
    for (unsigned i=0;i<Scheduled;++i) if (i!=1 && i!=4 && i!=5 && before.values[i]) {
        fprintf(stderr,"Unsafe baseline %s=%lld\n",keys[i],before.values[i]); return 1;
    }
    kern_return_t kr;
    const XeNativeTrace *(*lastTrace)(void)=xeNativeLastTrace;
    if (stage>=XeComputeStage) {
        void *module=dlopen("/Library/GPUBundles/XeMTLDriver.bundle/Contents/MacOS/XeMTLDriver",RTLD_NOW|RTLD_LOCAL);
        if (!module) { fprintf(stderr,"%s\n",dlerror()); return 1; }
        const XeNativeAPI *(*factory)(void)=dlsym(module,"xeNativeAccel");
        const XeNativeAPI *api=factory ? factory():NULL;
        lastTrace=dlsym(module,"xeNativeLastTraceV2");
        if (!lastTrace || !api || api->version!=1 || !api->compile(stage,&work)) {
            fputs("Xe native AIR compilation failed\n",stderr); return 1;
        }
        kr=api->run(service,stage,&work,&out);
    } else kr=xeNativeRun(service,stage,NULL,&out);
    const XeNativeTrace *t=lastTrace();
    printf("stage=%s %.3fms opened=%u queried=%u name=%.64s kr=0x%x ",names[stage],
           (clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start)/1e6,out.identity.opened,out.identity.queried,
           out.identity.name,kr);
    printf("step=%s",t->step);
    if (!strcmp(t->step,"alloc") || !strcmp(t->step,"shmem")) printf(":%u",t->index);
    if (!strcmp(t->step,"open") || !strcmp(t->step,"query")) printf(" index=%u",t->index);
    if (t->va) printf(" va=0x%llx",t->va);
    if (!strcmp(t->step,"alloc")) printf(" reply_va=0x%llx",t->returnedVA);
    printf(" id=%u reply_len=%zu ",t->id,t->replyLength);
    if (kr && !strcmp(t->step,"wait")) {
        const XeWaitTrace *w=&t->wait;
        printf("wait_idx=%u msgh_id=%d msgh_size=%u hdr_size=%u hdr_type=%u ref=0x%llx "
               "notif_res=0x%x arg0=0x%llx arg1=0x%llx arg6=0x%llx ",w->index,w->messageID,
               w->messageSize,w->headerSize,w->headerType,w->ref,w->result,w->arg0,w->arg1,w->arg6);
    }
    if (!readSnapshot(service,&after)) { puts("missing counters"); return 1; }
    if (out.expected) printf("readback=%u/%u ",out.checked,out.expected);
    if (stage && !kr) printf("async=scheduled+completed ");
    int failed=kr!=0;
    for (unsigned i=0;i<Fields;++i) {
        if (i==Scheduled) printf("\n  XeM1Counters");
        if (i==0 || i==7) printf("\n  %s",i ? "XeCounters":"XeGraphicsDiag");
        int64_t delta=after.values[i]-before.values[i];
        printf(" %s=%+lld",keys[i],delta);
        if (i>=Scheduled) {
            unsigned irq=stage==XeCopyStage ? 3:stage==XeComputeStage ? 2:1;
            if (delta!=(stage && (i==Scheduled || i==Scheduled+irq))) failed=1;
        } else if (i!=1 && i!=4 && i!=5 && delta) failed=1;
    }
    printf("\n%s %s\n",names[stage],failed ? "FAIL":"PASS");
    return failed;
}
static void timeout(int sig) {
    (void)sig;
    const char message[]="stage timeout\n";
    (void)write(STDERR_FILENO,message,sizeof(message)-1);
    _exit(124);
}
int main(int argc,char **argv) {
    if (argc!=2 || strncmp(argv[1],"--stage=",8)) return 64;
    const char *arg=argv[1]+8;
    unsigned stage=0;
    while (stage<5 && strcmp(names[stage],arg)) ++stage;
    if (stage==5 && strcmp("all",arg)) return 64;
    setvbuf(stdout,NULL,_IONBF,0);
    if (signal(SIGALRM,timeout)==SIG_ERR) return 1;
    alarm(5);
    io_service_t service=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("XeGraphics"));
    if (!service || !IOObjectConformsTo(service,"XeGraphics")) {
        fputs("XeGraphics unavailable\n",stderr); return 69;
    }
    int status=0;
    for (unsigned i=0;i<5 && !status;++i) if (stage==5 || stage==i) {
        printf("begin %s\n",names[i]);
        alarm(i>=XeComputeStage ? 30:6);
        status=runStage(service,(enum XeStage)i);
    }
    IOObjectRelease(service);
    alarm(0);
    return status;
}
