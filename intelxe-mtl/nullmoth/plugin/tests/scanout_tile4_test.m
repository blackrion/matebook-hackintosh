// Offline, same build flags as surfimp_test.m. No driver or present client required.
#define NVMTL_TILE4_TEST 1
#import <IOKit/IOKitLib.h>
#include <stdlib.h>
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); abort(); } } while (0)
static int marks;
static int drain, unbindStatus, unbindCalls, probes, binds;
static uint32_t testSid = 17;
static kern_return_t scalar(io_connect_t c, uint32_t sel, const uint64_t *in, uint32_t count, uint64_t *out, uint32_t *n) {
    CHECK(c == 42 && (sel == 2 || in[1] == testSid));
    if (sel == 2) { CHECK(count == 2 && in[0] == testSid); if (in[1]) ++marks; out[0] = drain; }
    else if (in[0] == 4) {
        CHECK(sel == 1 && *n == 2 && count == 6 && in[2] == (binds ? 8192 : 4096));
        CHECK(in[3] == 11520ull * 1920 && in[5] == 11520);
        ++binds; out[0] = 0; out[1] = 4096;
    } else if (!in[0] && *n == 2) out[0] = 0;
    else if (!in[0]) {
        CHECK(sel == 1 && count == 6 && *n == 3 && !in[2] && in[3] >= 11520ull*1920 && in[5] == 11520);
        CHECK(in[4] == (2880ull | (1920ull << 32)));
        ++probes; out[0] = 0; out[2] = 1;
    } else { CHECK(sel == 1 && count == 6 && in[0] == 2); ++unbindCalls; out[0] = unbindStatus; }
    return KERN_SUCCESS;
}
#define getprogname() "WindowServer"
#define IOConnectCallScalarMethod scalar
#import <NVMTLDevice.m>
#undef IOConnectCallScalarMethod
static nvmtl_surfimp fakeImport = {.busy=1};
static nvmtl_surfimp *tileImport(IOSurfaceRef s) {
    fakeImport.base = IOSurfaceGetBaseAddress(s); ++fakeImport.busy; return &fakeImport;
}
static nvk_cmdbuf *recorded;
static nvk_image *targetImage, *sourceImage;
static nvmtl_scanbuf *backing;
static int sequence, submitResult;
static int tileAlias(nvk_buffer *buf, nvk_image *dst) {
    CHECK(buf == &backing->buf); targetImage = dst; sequence = 0;
    *dst = (nvk_image){.img=(VkImage)2,.w=2880,.h=1920}; return 0;
}
static int tileCopy(nvk_cmdbuf *c, nvk_image *src, nvk_image *dst) {
    CHECK(!sequence && src==sourceImage && dst==targetImage); recorded=c; sequence=1; return 0;
}
static int tileFlush(nvk_cmdbuf *c, nvk_image *dst) {
    CHECK(sequence==1 && recorded==c && dst==targetImage); sequence=2; return 0;
}
static int tileCmdBegin(nvk_queue *q, nvk_cmdbuf *c) { (void)q; (void)c; return 0; }
static int tileSubmitWait(nvk_cmdbuf *c, const char *label) { (void)c; (void)label; return submitResult; }
static void mockOpen(void) { g_nmxp = 42; }
static int dedicated, allocations, destroyed;
static void mockInit(void) { g_state = 1; }
static VkResult createBuf(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *cb, VkBuffer *out) {
    (void)d; (void)ci; (void)cb; *out = (VkBuffer)1; return VK_SUCCESS;
}
static void destroyBuf(VkDevice d, VkBuffer b, const VkAllocationCallbacks *cb) {
    (void)d; (void)cb; CHECK(b == (VkBuffer)1); ++destroyed;
}
static void requirements(VkDevice d, VkBuffer b, VkMemoryRequirements *mr) {
    (void)d; (void)b; *mr = (VkMemoryRequirements){4096,4096,1};
}
static void bufferReq(VkDevice d, const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req) {
    (void)d; CHECK(info->buffer == (VkBuffer)1);
    ((VkMemoryDedicatedRequirements *)req->pNext)->requiresDedicatedAllocation = dedicated == 1;
}
static void imageReq(VkDevice d, const VkImageMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req) {
    (void)d; CHECK(info->image == (VkImage)2);
    ((VkMemoryDedicatedRequirements *)req->pNext)->requiresDedicatedAllocation = dedicated == 2;
}
static PFN_vkVoidFunction proc(VkDevice d, const char *name) {
    (void)d;
    if (dedicated == 3) return NULL;
    if (!strcmp(name,"vkGetBufferMemoryRequirements2")) return (PFN_vkVoidFunction)bufferReq;
    CHECK(!strcmp(name,"vkGetImageMemoryRequirements2")); return (PFN_vkVoidFunction)imageReq;
}
static VkResult allocate(VkDevice d, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *cb, VkDeviceMemory *out) {
    (void)d; (void)cb; (void)out;
    const VkMemoryAllocateFlagsInfo *flags = info->pNext;
    CHECK(flags->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO && flags->flags == VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT);
    const VkMemoryDedicatedAllocateInfo *ded = flags->pNext;
    if (allocations++) CHECK(ded && ded->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO && ded->buffer == (VkBuffer)1);
    else CHECK(!ded);
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static int imageDrops;
static VkResult formats(VkPhysicalDevice d, const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *out) {
    (void)d; (void)info; out->imageFormatProperties.maxExtent=(VkExtent3D){4096,4096,1};
    out->imageFormatProperties.sampleCounts=VK_SAMPLE_COUNT_1_BIT; return VK_SUCCESS;
}
static PFN_vkVoidFunction instanceProc(VkInstance instance, const char *name) {
    (void)instance; CHECK(!strcmp(name,"vkGetPhysicalDeviceImageFormatProperties2")); return (PFN_vkVoidFunction)formats;
}
static VkResult createImg(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *cb, VkImage *out) {
    (void)d; (void)ci; (void)cb; *out=(VkImage)2; return VK_SUCCESS;
}
static void imageMemory(VkDevice d, VkImage img, VkMemoryRequirements *mr) {
    (void)d; (void)img; *mr=(VkMemoryRequirements){4096,4096,1};
}
static void destroyImg(VkDevice d, VkImage img, const VkAllocationCallbacks *cb) {
    (void)d; (void)cb; CHECK(img==(VkImage)2); ++imageDrops;
    if (backing) CHECK(backing->refs == 3); // destroy precedes unref
}
static void allocationChain(void) {
    pthread_once(&g_vk_once,mockInit);
    pvkCreateBuffer=createBuf; pvkDestroyBuffer=destroyBuf; pvkGetBufferMemoryRequirements=requirements;
    pvkGetDeviceProcAddr=proc; pvkAllocateMemory=allocate;
    g_memp.memoryTypeCount=1; g_memp.memoryTypes[0].propertyFlags=7;
    nvk_buffer b; uint64_t va;
    dedicated=1; CHECK(nvmtl_scanout_alloc(4096,&b,&va,1,1) && !b.buf && !allocations && destroyed==1);
    pvkGetInstanceProcAddr=instanceProc; pvkCreateImage=createImg; pvkGetImageMemoryRequirements=imageMemory; pvkDestroyImage=destroyImg;
    dedicated=2; nvk_image img={0};
    CHECK(nvmtl_vk_scanout_tile4_create(2880,1920,VK_FORMAT_B8G8R8A8_UNORM,0,11520,&b,&va,&img));
    CHECK(imageDrops==1 && !allocations && destroyed==1 && !img.img && !b.buf);
    dedicated=3;
    CHECK(nvmtl_tile_requires_dedicated((VkBuffer)1,NULL) && nvmtl_tile_requires_dedicated(NULL,(VkImage)2));
    CHECK(nvmtl_vk_scanout_tile4_create(2880,1920,VK_FORMAT_B8G8R8A8_UNORM,1,11520,&b,&va,&img));
    CHECK(!allocations && !img.img && !b.buf && imageDrops==2);
    dedicated=0; CHECK(!nvmtl_tile_requires_dedicated(NULL,(VkImage)2));
    CHECK(nvmtl_scanout_alloc(4096,&b,&va,1,1) && allocations==1);
    CHECK(nvmtl_vk_scanout_buffer(4096,&b,&va,1) && allocations==2 && destroyed==3);
}
static void capabilities(void) {
    uint64_t out[] = {0,0,1};
    CHECK(!nvmtl_tile4_cap(1,0x8086,NULL,2,out));
    CHECK(!nvmtl_tile4_cap(0,0x8086,NULL,3,out));
    CHECK(!nvmtl_tile4_cap(1,0x8086,"0",3,out));
    CHECK(nvmtl_tile4_cap(1,0x8086,NULL,3,out));
    out[0] = 4; CHECK(!nvmtl_tile4_cap(1,0x8086,NULL,3,out));
    out[0] = 0; out[2] = 2; CHECK(!nvmtl_tile4_cap(1,0x8086,NULL,3,out));
    g_integrated = 1; g_vendor = 0x8086;
    setenv("NVMTL_SCANOUT_TILE4","0",1);
    CHECK(!nvmtl_vk_scanout_tile4_cap(17,2880,1920,11520));
    unsetenv("NVMTL_SCANOUT_TILE4");
    CHECK(!nvmtl_vk_scanout_tile4_cap(17,2880,0,11520));
    CHECK(!nvmtl_vk_scanout_tile4_cap(17,2880,1920,11584));
    CHECK(nvmtl_vk_scanout_tile4_cap(17,2880,1920,11520) && probes == 1);
    VkPhysicalDeviceMemoryProperties mem = {.memoryTypeCount=3};
    mem.memoryTypes[0].propertyFlags = 15; mem.memoryTypes[1].propertyFlags = 7; mem.memoryTypes[2].propertyFlags = 3;
    CHECK(nvmtl_scanout_type(&mem,7,7) == 1);
    CHECK(nvmtl_scanout_type(&mem,5,7) < 0 && nvmtl_scanout_type(&mem,7,5) < 0);
}
static void holds(void) {
    for (int i=0; i<3; ++i) for (int j=0; j<3; ++j) if (i != j) {
        nvmtl_scanbuf *b = calloc(1,sizeof *b); b->refs = 1;
        nvmtl_scanout e = {.sb=b,.sid=17,.state=1,.tiled=1,.va=123};
        ++b->refs;
        nvmtl_scanbuf *part = nvmtl_scanbuf_hold_locked(&e);
        CHECK(b->refs == 3 && !nvmtl_scanout_drop(&e));
        nvmtl_scanbuf other = {0};
        CHECK(nvmtl_scan_matches(&e,b,123) && !nvmtl_scan_matches(&e,&other,123) && !nvmtl_scan_matches(&e,b,124));
        int order[] = {i,j,3-i-j};
        for (int k=0;k<3;++k) {
            if (order[k] == 0) nvmtl_scanbuf_release(b);
            if (order[k] == 1) nvmtl_scanbuf_release(part);
            if (order[k] == 2) {
                if (k == 0) { CHECK(!nvmtl_scanout_drop(&e)); continue; }
                int calls = unbindCalls;
                drain = 4; CHECK(!nvmtl_scanout_drop(&e) && e.sb == b && calls == unbindCalls);
                drain = 0; unbindStatus = 4; CHECK(!nvmtl_scanout_drop(&e) && e.sb == b && e.state == 1);
                drain = 7; unbindStatus = 0; CHECK(nvmtl_scanout_drop(&e) && !e.sb);
            }
        }
        if (e.sb) CHECK(e.sb->refs == 1 && nvmtl_scanout_drop(&e));
    }
}
static void busyTile(NVMTLTexture *writer, nvmtl_scanout *e) {
    backing=e->sb; sourceImage=&writer->_i;
    int drops=imageDrops;
    for (submitResult=0; submitResult>=-1; --submitResult) {
        pthread_mutex_lock(&g_scanout_mx);
        CHECK(nvmtl_scanout_flush(writer,e)==submitResult && sequence==2);
        CHECK(backing->refs==2 && imageDrops==++drops);
        nvmtl_scanout_put(e);
    }
    NVMTLSubmissionPart *p=[NVMTLSubmissionPart new];
    p->commands.cb=(VkCommandBuffer)1;
    nvmtl_fold_surface_out(p,writer);
    CHECK(p->nFold==1 && p->foldTileDst[0] && p->foldScan[0]==backing && backing->refs==3);
    CHECK(sequence==2 && recorded==&p->commands && targetImage==&p->foldTileDst[0]->dst);
    CHECK(e->pendingPub==1 && p->foldScanGen[0]==e->bindGen && p->foldScanSid[0]==testSid);
    p->isyncPublish=YES; p->commands.shared_sync=1;
    nvmtl_part_published_at_submit((__bridge void *)p);
    CHECK(p->vpubDone && !p->foldPublished && e->pendingPub==1 && p->foldScanGen[0]==e->bindGen);
    p->foldP4[0]=YES;
    nvmtl_ws_defer_part(nil,writer,NO,YES,YES,testSid,p);
    NVMTLDeferredPublication *pub=nvmtl_ws_deferred[@(testSid)].firstObject;
    CHECK(pub && pub->scanGen==e->bindGen && p->foldPublished==1 && !p->foldScanGen[0]);
    nvmtl_ws_defer_part(nil,writer,NO,YES,YES,testSid,p);
    CHECK(nvmtl_ws_deferred[@(testSid)].firstObject==pub && e->pendingPub==1);
    [nvmtl_ws_deferred removeObjectForKey:@(testSid)];
    drain=0; int before=marks;
    CHECK(nvmtl_ws_publish_settled(@[pub],nil));
    nvmtl_fold_publish_slot(p,0,writer,nil);
    CHECK(marks==before+1 && !e->pendingPub);
    p->commands.cb=NULL; nvmtl_fold_release(p);
    CHECK(imageDrops==++drops && backing->refs==2 && fakeImport.busy==1);
    backing=NULL;
}
static void generations(void) {
    unsetenv("NVMTL_SCANOUT");
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@2880, (id)kIOSurfaceHeight:@1920,
        (id)kIOSurfacePixelFormat:@(0x42475241u), (id)kIOSurfaceBytesPerElement:@4 });
    CHECK(s); testSid = IOSurfaceGetID(s);
    NVMTLTexture *a = [NVMTLTexture new], *b = [NVMTLTexture new];
    for (NVMTLTexture *t in @[a,b]) {
        t->_surf = s; t->_fmt = MTLPixelFormatBGRA8Unorm;
        t->_i = (nvk_image){.bpp=4,.w=2880,.h=1920,.mtl_type=2};
        t->_scanBuf = calloc(1,sizeof(nvmtl_scanbuf)); t->_scanBuf->refs = 1;
        t->_scanBuf->buf.size = 11520ull * 1920; t->_scanVa = t == a ? 4096 : 8192;
    }
    nvmtl_scanout *e = &g_scanout[0];
    nvmtl_scanbuf *linear = calloc(1,sizeof *linear); linear->refs = 1;
    *e = (nvmtl_scanout){.sid=testSid,.surf=(IOSurfaceRef)CFRetain(s),.w=2880,.h=1920,.pitch=11520,.state=1,.sb=linear,.bindGen=++g_scanout_gen};
    uint64_t old = e->bindGen;
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    for (int cancel=0; cancel<2; ++cancel) {
        pthread_mutex_lock(&g_scanout_mx);
        nvmtl_fold_reserve_locked(part,e); part->nFold=1;
        CHECK(e->pendingPub==1 && !nvmtl_scanout_drop(e)); nvmtl_scanout_put(e);
        CHECK(nvmtl_scanout_get(a)==e && !e->tiled && !binds);
        nvmtl_fold_targets target = nvmtl_fold_destinations(e,NULL,(nvmtl_p4_decision){1,0,0});
        CHECK(target.scan==&linear->buf && !target.flush); nvmtl_scanout_put(e);
        drain=0;
        if (!cancel) {
            part->foldP4[0]=YES;
            nvmtl_fold_publish_slot(part,0,a,nil);
            CHECK(marks==1 && !e->pendingPub && !part->foldScanGen[0]);
        }
        nvmtl_fold_release(part); CHECK(!e->pendingPub && !part->foldScanGen[0]);
    }
    unbindStatus=4; CHECK(nvmtl_scanout_get(a)==e && !e->tiled); nvmtl_scanout_put(e);
    // Linear fallback with tileFallback=1 stays linear until recheck sees Tile4 capability ready, then upgrades.
    e->tileFallback = 1; e->checked = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    unbindStatus = 0;
    CHECK(nvmtl_scanout_get(a) == e && !e->tiled && binds == 0); nvmtl_scanout_put(e);
    e->checked = 0;
    e = nvmtl_scanout_get(a);
    CHECK(e && e->tiled && e->sb == a->_scanBuf && binds == 1); nvmtl_scanout_put(e);
    e = nvmtl_scanout_get(a); CHECK(e && binds == 1); nvmtl_scanout_put(e);
    pthread_mutex_lock(&g_scanout_mx);
    nvmtl_fold_reserve_locked(part,e); part->nFold=1;
    pthread_mutex_unlock(&g_scanout_mx);
    CHECK(nvmtl_scanout_p4_publish(testSid,old) && marks==1 && e->pendingPub==1);
    nvmtl_fold_release(part);
    uint64_t va=0; nvmtl_scanbuf *alias = nvmtl_scanout_reuse(testSid,s,2880,1920,11520,&va);
    CHECK(alias==a->_scanBuf && va==4096 && alias->refs==3 && binds==1);
    nvmtl_scanbuf_release(alias);
    drain = 4; e=nvmtl_scanout_get(b); CHECK(e && e->sb==a->_scanBuf && binds == 1 && a->_scanBuf->refs == 2); nvmtl_scanout_put(e);
    busyTile(b,e);
    drain = 0; e = nvmtl_scanout_get(b);
    CHECK(e && e->sb == b->_scanBuf && binds == 2 && a->_scanBuf->refs == 1);
    CHECK(nvmtl_scanout_drop(e)); nvmtl_scanout_put(e);
    // A recovered part pins storage, but must not pin the SID binding.
    int drops=imageDrops;
    for (int result=-3; result>=-4; --result) {
        backing=calloc(1,sizeof *backing); backing->refs=2;
        *e=(nvmtl_scanout){.state=1,.sid=testSid,.sb=backing,.tiled=1,.bindGen=++g_scanout_gen};
        NVMTLSubmissionPart *q=[NVMTLSubmissionPart new];
        pthread_mutex_lock(&g_scanout_mx);
        nvmtl_fold_reserve_locked(q,e);
        q->foldTileDst[0]=nvmtl_tile_copy_create(e); q->foldScan[0]=q->foldTileDst[0]->held;
        q->foldImp[0]=tileImport(s); q->nFold=1;
        CHECK(e->pendingPub==1 && !nvmtl_scanout_drop(e)); nvmtl_scanout_put(e);
        nvmtl_quarantine_part(q,result); nvmtl_fold_cancel_pending(q);
        CHECK(!q->foldScanGen[0] && !e->pendingPub && nvmtl_quarantined_parts.lastObject==q);
        CHECK(q->foldImp[0]==&fakeImport && q->foldTileDst[0] && q->foldScan[0]==backing && backing->refs==3);
        pthread_mutex_lock(&g_scanout_mx);
        CHECK(nvmtl_scanout_drop(e) && backing->refs==2 && imageDrops==drops); nvmtl_scanout_put(e);
        nvmtl_scanbuf_release(backing);
    }
    backing=calloc(1,sizeof *backing); backing->refs=2;
    nvmtl_scanout timeout={.sb=backing,.tiled=1}; submitResult=-5;
    __weak NVMTLTexture *weakSrc = nil;
    nvmtl_scanbuf *srcBuf = calloc(1,sizeof *srcBuf); srcBuf->refs = 1;
    @autoreleasepool {
        NVMTLTexture *src = [NVMTLTexture new];
        src->_i = (nvk_image){.img=(VkImage)9,.bpp=4,.w=2880,.h=1920,.mtl_type=2};
        src->_scanBuf = srcBuf; src->_scanVa = 12288;
        weakSrc = src;
        sourceImage = &src->_i;
        pthread_mutex_lock(&g_scanout_mx);
        CHECK(nvmtl_scanout_flush(src,&timeout)==-5 && sequence==2);
        CHECK(g_quarantined_tile_copies && g_quarantined_tile_copies->held==backing && &g_quarantined_tile_copies->dst==targetImage);
        CHECK(g_quarantined_tile_copies->src == (__bridge const void *)src);
        CHECK(backing->refs==3 && !backing->recoveredHolds && imageDrops==drops && !nvmtl_scanout_drop(&timeout));
        nvmtl_scanout_put(&timeout);
        src = nil;
    }
    // Caller released last strong reference after -5: quarantined copy keeps source image and backing alive.
    CHECK(weakSrc != nil && srcBuf->refs == 1 && imageDrops == drops);
    nvmtl_scanbuf_release(backing); nvmtl_scanbuf_release(backing); backing=NULL;
    a->_surf = b->_surf = NULL; CFRelease(s);
}
#include "../nvmtl_tile4_poll.h"
static int pollCount;
static int alternatingProbe(void) { return pollCount++ & 1; }
static int slowFirstCalls;
static int slowFirstProbe(void) {
    __atomic_fetch_add(&slowFirstCalls, 1, __ATOMIC_RELAXED);
    usleep(5000);
    return 1;
}
static nvmtl_tile4_poll g_race_poll = NVMTL_TILE4_POLL_INIT;
static int g_race_go;
static void *raceWorker(void *arg) {
    while (!__atomic_load_n(&g_race_go, __ATOMIC_ACQUIRE)) {}
    *(int *)arg = nvmtl_tile4_refresh(&g_race_poll, 100, slowFirstProbe);
    return NULL;
}
static int transientStep;
static int transientProbe(void) {
    int s = transientStep++;
    return s == 0 ? -1 : (s == 1 ? 1 : -1);
}
int main(void) {
    g_nvmtl_tile4_hooks = (nvmtl_tile4_test_hooks){
        .surf_import = tileImport,
        .tile_alias = tileAlias,
        .tile_copy = tileCopy,
        .tile_flush = tileFlush,
        .cmd_begin = tileCmdBegin,
        .submit_wait = tileSubmitWait,
    };
    nvmtl_tile4_poll poll = NVMTL_TILE4_POLL_INIT;
    CHECK(!nvmtl_tile4_refresh(&poll, 0, alternatingProbe));
    CHECK(!nvmtl_tile4_refresh(&poll, 999999999, alternatingProbe) && pollCount == 1);
    CHECK(nvmtl_tile4_refresh(&poll, 1000000000, alternatingProbe));
    CHECK(!nvmtl_tile4_refresh(&poll, 2000000000, alternatingProbe));
    CHECK(nvmtl_tile4_refresh(&poll, 3000000000ull, alternatingProbe));
    // Transient -1 retries after 50 ms and preserves last known ready state on transient lookup miss.
    nvmtl_tile4_poll trans = NVMTL_TILE4_POLL_INIT;
    CHECK(!nvmtl_tile4_refresh(&trans, 1000, transientProbe) && transientStep == 1);
    CHECK(!nvmtl_tile4_refresh(&trans, 49999999ull, transientProbe) && transientStep == 1);
    CHECK(nvmtl_tile4_refresh(&trans, 50001000ull, transientProbe) && transientStep == 2);
    CHECK(nvmtl_tile4_refresh(&trans, 1050001000ull, transientProbe) && transientStep == 3);
    // Concurrent first-probe callers all observe the authoritative initial capability without false negatives.
    pthread_t th[8]; int outs[8] = {0};
    for (int i = 0; i < 8; ++i) CHECK(!pthread_create(&th[i], NULL, raceWorker, &outs[i]));
    __atomic_store_n(&g_race_go, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 8; ++i) { pthread_join(th[i], NULL); CHECK(outs[i] == 1); }
    CHECK(slowFirstCalls == 1);
    // Missing or non-boolean IORegistry property returns -1 (transient retry), distinct from explicit kCFBooleanFalse (0).
    CFNumberRef badProp = (__bridge CFNumberRef)@(1);
    CHECK(nvmtl_detail_tile4_cfprop(0, kCFBooleanTrue) == -1);
    CHECK(nvmtl_detail_tile4_cfprop(1, NULL) == -1);
    CHECK(nvmtl_detail_tile4_cfprop(1, badProp) == -1);
    CHECK(nvmtl_detail_tile4_cfprop(1, kCFBooleanFalse) == 0);
    CHECK(nvmtl_detail_tile4_cfprop(1, kCFBooleanTrue) == 1);
    pthread_once(&g_nmxp_once,mockOpen);
    capabilities(); allocationChain(); holds();
    @autoreleasepool { generations(); }
    nvmtl_scanbuf sb = {0}; nvk_buffer host = {0};
    nvmtl_scanout e = {.sb=&sb,.tiled=1};
    for (int p=0;p<2;++p) {
        nvmtl_fold_targets d = nvmtl_fold_destinations(&e,&host,(nvmtl_p4_decision){p,0,0});
        CHECK(d.flush && !d.host && !d.scan);
    }
    nvmtl_fold_targets d = nvmtl_fold_destinations(&e,&host,(nvmtl_p4_decision){0,1,0});
    CHECK(d.flush && d.host == &host && !d.scan);
    e.tiled = 0;
    d = nvmtl_fold_destinations(&e,&host,(nvmtl_p4_decision){0,1,0});
    CHECK(!d.flush && d.host == &host && d.scan == &sb.buf);
    puts("scanout_tile4_test OK");
}
