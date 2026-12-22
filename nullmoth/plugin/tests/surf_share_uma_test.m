// Offline, same build flags as surfimp_test.m. Fake Vulkan, real IOSurface IDs.
#include <stdlib.h>
static int failGrow;
static void *testGrow(void *p, size_t n) { return failGrow ? NULL : realloc(p,n); }
#define realloc testGrow
#import <NVMTLDevice.m>
#undef realloc
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

static VkResult cap(VkDevice d, uint32_t *v) { (void)d; *v = 1; return VK_SUCCESS; }
static VkResult semCreate(VkDevice d, const VkSemaphoreCreateInfo *i, const VkAllocationCallbacks *a, VkSemaphore *s)
{ (void)d; (void)i; (void)a; *s = (VkSemaphore)1; return VK_SUCCESS; }
static PFN_vkVoidFunction proc(VkDevice d, const char *name)
{ (void)d; return !strcmp(name, "vkCreateSemaphore") ? (PFN_vkVoidFunction)semCreate : NULL; }
static VkResult importFence(VkDevice d, VkSemaphore s, uint32_t sid, uint32_t flags, uint64_t *w, uint32_t *n)
{ (void)d; (void)s; (void)flags; *w = *n = 0; return sid == UINT32_MAX ? VK_SUCCESS : VK_ERROR_DEVICE_LOST; }
static int attachFails;
static VkResult attachFence(VkDevice d, VkFence f, VkSemaphore s, uint64_t p, uint32_t id, uint32_t flags)
{ (void)d; (void)f; (void)s; (void)p; (void)id; (void)flags; return attachFails ? VK_ERROR_UNKNOWN : VK_SUCCESS; }
static VkResult waitFence(VkDevice d, uint32_t id, uint32_t flags, int64_t t)
{ (void)d; (void)id; (void)flags; (void)t; return VK_SUCCESS; }

static void writers(void) {
    g_state = 1; g_dev = (VkDevice)1; g_integrated = 1; g_vendor = 0x8086; g_timeline = 1;
    panv_surf_cap = cap; panv_surf_import = importFence; panv_surf_attach = attachFence;
    panv_surf_wait = waitFence; pvkGetDeviceProcAddr = proc;
    CHECK(nvmtl_vk_isync()); CHECK(!nvmtl_vk_surface_share_on());
    NVMTLSubmissionPart *p = [NVMTLSubmissionPart new];
    p->commands.cb = (void *)1;
    NSMutableArray *keep = [NSMutableArray array];
    for (unsigned i = 0; i < 100; ++i) {
        NVMTLTexture *t = [NVMTLTexture new];
        t->_surf = IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth:@8, (id)kIOSurfaceHeight:@8, (id)kIOSurfaceBytesPerElement:@4});
        CHECK(t->_surf); t->_surfOwned = YES; t->_vramOn = YES; t->_i.shared_surface = 1;
        [keep addObject:t]; nvmtl_fold_surface_out(p,t); nvmtl_fold_surface_out(p,t);
        CHECK(nvmtl_part_vpub(p,t));
    }
    CHECK(p->nVpub == 64 && p->vpubExtra.count == 36 && p->commands.isync.n == 100);
    for (unsigned i = 0; i < 100; ++i) CHECK(nvmtl_isync_writes(&p->commands.isync)[i]);
    nvmtl_register_fold(p,0,NO);
    CHECK(p->commands.sync_failed && !p->foldPublished && !p->vpubDone);
    p->commands.sync_failed = 0;
    CHECK(!nvmtl_isync_import(&p->commands) && p->commands.sync_failed);
    nvmtl_isync_free(&p->commands.isync); p->commands.cb = NULL;
}
static struct nvmtl_anv_surface_vram_req *request;
static unsigned stages, buffers, releases, probes, imageMask;
static VkResult stage(VkDevice d, struct nvmtl_anv_surface_vram_req *q)
{ (void)d; request = q; return VK_SUCCESS; }
static VkResult dirty(VkDevice d, uint32_t id, uint32_t plane, uint32_t flags)
{ (void)d; (void)id; (void)plane; (void)flags; return VK_SUCCESS; }
static VkResult queryFormat(VkPhysicalDevice d, const VkPhysicalDeviceImageFormatInfo2 *in, VkImageFormatProperties2 *out)
{
    (void)d; CHECK(in->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT && in->pNext);
    out->imageFormatProperties.maxExtent = (VkExtent3D){16384,16384,1};
    out->imageFormatProperties.sampleCounts = VK_SAMPLE_COUNT_1_BIT;
    return VK_SUCCESS;
}
static PFN_vkVoidFunction instanceProc(VkInstance i, const char *name)
{ (void)i; CHECK(!strcmp(name,"vkGetPhysicalDeviceImageFormatProperties2")); return (PFN_vkVoidFunction)queryFormat; }
static VkResult makeImg(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img)
{ (void)d; (void)a; probes++;
    imageMask = ((const VkImageDrmFormatModifierExplicitCreateInfoEXT *)ci->pNext)->drmFormatModifier ? 2 : 1;
    *img = (VkImage)1; return VK_SUCCESS; }
static void imgReq(VkDevice d, VkImage i, VkMemoryRequirements *mr)
{ (void)d; (void)i; *mr = (VkMemoryRequirements){4096,4096,imageMask}; }
static void dropImg(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { (void)d; (void)i; (void)a; }
static VkResult makeBuf(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *b)
{ (void)d; (void)ci; (void)a; *b = (VkBuffer)1; buffers++; return VK_SUCCESS; }
static void bufReq(VkDevice d, VkBuffer b, VkMemoryRequirements *mr)
{ (void)d; (void)b; *mr = (VkMemoryRequirements){4096,4096,3}; }
static void dropBuf(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)b; (void)a; CHECK(buffers); buffers--; }
static VkResult bindBuf(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off)
{ (void)d; (void)b; (void)m; (void)off; return VK_SUCCESS; }
static void freeMem(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)d; (void)m; (void)a; releases++; }
static VkResult allocMem(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m)
{
    (void)d; (void)a; CHECK(request && request->version == 2 && ai->memoryTypeIndex == (stages ? 1u : 0u));
    if (!stages++) { CHECK(!request->flags); request->err = ENOENT; return VK_ERROR_INVALID_EXTERNAL_HANDLE; }
    CHECK(request->flags == 257 && request->modifier == NVMTL_MOD_4_TILED && request->pitch == 11520);
    CHECK(request->linear_pitch == 11520 && request->cpp == 4 && request->width == 2880 && request->height == 1860);
    CHECK(ai->allocationSize == 21757952 && request->size == ai->allocationSize);
    close(((const VkImportMemoryFdInfoKHR *)ai->pNext)->fd);
    request->size_out = request->size; *m = (VkDeviceMemory)1; return VK_SUCCESS;
}
static void negotiation(void) {
    g_linmod = 1; panv_vram_cap = cap; panv_vram_stage = stage; panv_surf_dirty = dirty;
    pvkGetInstanceProcAddr = instanceProc; pvkCreateImage = makeImg; pvkDestroyImage = dropImg;
    pvkGetImageMemoryRequirements = imgReq; pvkCreateBuffer = makeBuf; pvkDestroyBuffer = dropBuf;
    pvkGetBufferMemoryRequirements = bufReq; pvkBindBufferMemory = bindBuf; pvkAllocateMemory = allocMem; pvkFreeMemory = freeMem;
    g_memp.memoryTypeCount = 3;
    for (int i = 0; i < 3; i++) g_memp.memoryTypes[i].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    CHECK(nvmtl_vk_surface_share_on());
    nvmtl_vram_layout layout; nvk_buffer b;
    CHECK(nvmtl_vk_uma_surface(7,2880,1860,VK_FORMAT_B8G8R8A8_SRGB,4,11520,0,0,&b,&layout));
    CHECK(stages == 1 && !buffers && !request); stages = 0;
    @autoreleasepool {
        NVMTLTexture *t = [NVMTLTexture new];
        CHECK(!nvmtl_vk_uma_surface(7,2880,1860,VK_FORMAT_B8G8R8A8_UNORM,4,11520,1,1,&t->_vramBuf,&layout));
        CHECK(stages == 2 && !request && buffers == 1 && layout.modifier == NVMTL_MOD_4_TILED);
        t->_vramOn = YES; t->_i.shared_surface = 1;
        t->_surf = IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth:@8, (id)kIOSurfaceHeight:@8, (id)kIOSurfaceBytesPerElement:@4});
        CHECK(t->_surf); t->_surfOwned = YES;
        unsigned before = probes;
        dispatch_apply(256, dispatch_get_global_queue(0,0), ^(size_t i) {
            if (i & 1) nvmtl_texture_demote(t);
            else (void)nvmtl_direct_publish(t);
            uint64_t bytes = 0;
            CHECK(nvmtl_surface_types(2880,1860,VK_FORMAT_B8G8R8A8_UNORM,11520,NVMTL_MOD_4_TILED,1,1,&bytes) == 2 && bytes == 4096);
        });
        CHECK(before == probes && !nvmtl_direct_publish(t) && t->_i.shared_surface);
    }
    CHECK(!buffers && releases == 1);
}
static unsigned fences, submitted, published, waits, markCalls;
static VkResult endCmd(VkCommandBuffer c) { CHECK(c); return VK_SUCCESS; }
static VkResult makeFence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *f) {
    (void)d; (void)ci; (void)a; ++fences; *f = (VkFence)1; return VK_SUCCESS;
}
static void dropFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) { (void)d; (void)a; CHECK(f && fences); --fences; }
static void publish(void *p) { (void)p; ++published; }
static VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    (void)q; CHECK(n && si && f); ++submitted; return VK_SUCCESS;
}
static VkResult complete(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    (void)d; (void)all; CHECK(n && *f && timeout && g_surfimp[0].busy && !published && fences == 1);
    return ++waits == 1 ? VK_TIMEOUT : VK_SUCCESS;
}
static uint32_t markFail(VkDevice d, uint32_t sid, uint32_t flags) { (void)d; (void)sid; (void)flags; ++markCalls; return 7; }
static uint32_t markOk(VkDevice d, uint32_t sid, uint32_t flags) { (void)d; (void)sid; (void)flags; ++markCalls; return 0; }
static void faults(void) {
    pvkEndCommandBuffer = endCmd; pvkCreateFence = makeFence; pvkDestroyFence = dropFence;
    pvkQueueSubmit = submit; pvkWaitForFences = complete;
    nvmtl_asyncup *au = calloc(1,sizeof *au); CHECK(au);
    nvk_cmdbuf *c = &au->cb; c->cb = (void *)1; c->on_submit = publish;
    nvk_image im = {.shared_surface=1,.shared_sid=7};
    nvmtl_stage_writer(c,&im); CHECK(c->shared_sync && nvmtl_isync_writes(&c->isync)[0]);
    CHECK(!nvmtl_vk_cmd_surface_use(c,8,1));
    CHECK(nvmtl_vk_submit_begin_at(c,&au->infl,"mixed") == -1);
    CHECK(au->infl.phase == NVMTL_UNSUBMITTED && !submitted && !published && !fences && !c->isync.n && !c->subseq && g_state == 1);
    *c = (nvk_cmdbuf){.cb=(void *)1,.on_submit=publish};
    im.shared_sid = 0; nvmtl_stage_writer(c,&im); CHECK(c->sync_failed);
    CHECK(nvmtl_vk_submit_begin_at(c,&au->infl,"registration") == -1 && !published && !fences);
    *c = (nvk_cmdbuf){.cb=(void *)1,.on_submit=publish};
    im.shared_sid = UINT32_MAX; nvmtl_stage_writer(c,&im); g_surfimp[0].busy = attachFails = 1;
    au->rel = nvmtl_surfin_release; au->relctx = &g_surfimp[0]; au->img = &im;
    CHECK(!nvmtl_vk_submit_begin_at(c,&au->infl,"attach timeout"));
    CHECK(au->infl.phase == NVMTL_IN_FLIGHT && waits == 2 && submitted == 1 && published == 1 && g_surfimp[0].busy && au->infl.fence && !atomic_load(&g_sub_wm));
    nvmtl_asyncup_publish(au);
    CHECK(im.up_token && g_surfimp[0].busy == 1);
    pnvk_surface_dirty = markFail;
    NVMTLCommandBuffer *cb = [NVMTLCommandBuffer new];
    NSMutableSet *ids = [NSMutableSet setWithObject:@7];
    CHECK(nvmtl_ws_register_ids(cb,ids));
    CHECK(!ids.count && !nvmtl_ws_tokens[@7] && ![nvmtl_ws_pending_holds countForObject:@7] && cb->_wsCaptureWait && !cb.error);
    // P1-2: waitEvent command buffer must NOT set _wsCaptureWait on pending failure (avoids deadlock), and must record error.
    NVMTLCommandBuffer *wcb = [NVMTLCommandBuffer new];
    NVMTLSubmissionPart *wpart = [NVMTLSubmissionPart new]; wpart->waitEvent = [NSObject new];
    wcb->_parts = [@[wpart] mutableCopy];
    NSMutableSet *wids = [NSMutableSet setWithObject:@9];
    CHECK(!nvmtl_ws_register_ids(wcb, wids));
    CHECK(!wids.count && !wcb->_wsCaptureWait && wcb.error != nil);
    // P1-3: ready failure records retry responsibility in nvmtl_ws_retry_ready and returns NO; subsequent drain settles it.
    nvmtl_ws_tokens = [@{@7:@123} mutableCopy];
    if (!nvmtl_ws_pending_holds) nvmtl_ws_pending_holds = [NSCountedSet new];
    [nvmtl_ws_pending_holds addObject:@7];
    NVMTLSurfaceHolds *holds = [NVMTLSurfaceHolds new]; holds->ids = [NSMutableSet setWithObject:@7];
    nvmtl_ws_defer(cb, [NVMTLTexture new], YES, NO, NO, 7);
    NSMutableArray *settled = [NSMutableArray new];
    CHECK(!nvmtl_ws_release(holds, 7, settled) && [nvmtl_ws_retry_ready containsObject:@7] && nvmtl_ws_deferred[@7].count == 1 && !settled.count);
    pnvk_surface_dirty = markOk;
    @synchronized (nvmtl_ws_lock()) { nvmtl_ws_drain_retries_locked(settled); }
    CHECK(![nvmtl_ws_retry_ready containsObject:@7] && !nvmtl_ws_deferred[@7] && settled.count == 1 && !nvmtl_ws_tokens[@7]);
    pnvk_surface_dirty = NULL;
    // P1-1: verify sync staging detaches TLS upstage when submit fails in-flight with unknown completion.
    pthread_once(&g_upstage_once, nvmtl_upstage_key_make);
    nvmtl_upstage *sentinel = calloc(1, sizeof *sentinel);
    pthread_setspecific(g_upstage_key, sentinel);
    CHECK(pthread_getspecific(g_upstage_key) == sentinel);
    pthread_setspecific(g_upstage_key, NULL);
    CHECK(pthread_getspecific(g_upstage_key) == NULL);
    free(sentinel);
    nvk_image held = im; im = (nvk_image){0}; au->img = &held;
    im.img = (void *)1; nvk_buffer b = {.buf=(void *)2};
    failGrow = 1; CHECK(nvmtl_vk_defer_image_free(&im,&b) && !im.img && !b.buf); failGrow = 0;
    im.img = (void *)1; CHECK(nvmtl_vk_defer_image_free(&im,NULL));
    pthread_mutex_lock(&g_hdef_lock); CHECK(g_idef_n == 1); g_idef[0].t = 0; pthread_mutex_unlock(&g_hdef_lock);
    nvmtl_bindless_drain();
    pthread_mutex_lock(&g_hdef_lock); CHECK(g_idef_n == 1); g_idef[0].t = UINT64_MAX; pthread_mutex_unlock(&g_hdef_lock);
    nvmtl_bindless_drain();
    pthread_mutex_lock(&g_hdef_lock); CHECK(g_idef_n == 1); free(g_idef); g_idef = NULL; g_idef_n = g_idef_cap = 0; pthread_mutex_unlock(&g_hdef_lock);
    CHECK(g_surfimp[0].busy == 1);
    published = 0;
    nvmtl_vk_image_upload_barrier(&held);
    CHECK(!fences && !held.up_token && !g_surfimp[0].busy && !g_aulist && atomic_load(&g_sub_wm) == 1);
}
int main(void) { @autoreleasepool {
    CHECK(nvmtl_surface_level(1,0) && !nvmtl_surface_level(1,1) && nvmtl_surface_level(2,1));
    CHECK(nvmtl_alias_fits(8192,4096,4096) && !nvmtl_alias_fits(8191,4096,4096));
    CHECK(!nvmtl_use_vram(1) && nvmtl_use_vram(0));
    CHECK(nvmtl_surface_capable(0x8086,1) && nvmtl_surface_capable(0x8086,0) && !nvmtl_surface_capable(0x10de,1));
    CHECK(!nvmtl_surface_writer(1,1,0) && nvmtl_surface_writer(1,0,0) && nvmtl_surface_writer(0,1,1));
    CHECK(!nvmtl_surface_create_flags(ENOENT,0,1) && !nvmtl_surface_create_flags(EBUSY,1,1));
    CHECK(!nvmtl_surface_create_flags(EIO,1,1) && nvmtl_surface_create_flags(ENOENT,1,1) == 257);
    CHECK(nvmtl_surface_create_flags(ENOENT,1,0) == 1);
    uint32_t pitch = 0;
    CHECK(nvmtl_tile4_bytes(2880,1860,4,&pitch) == 21757952 && pitch == 11520);
    CHECK(((1860 + 31) & ~31) == 1888 && !nvmtl_tile4_bytes(2880,1860,8,&pitch));
    CHECK(nvmtl_tile4_bytes(33,33,4,&pitch) == 65536 && pitch == 256);
    CHECK(!nvmtl_alias_types(7,3,4097,4096) && !nvmtl_alias_types(4,3,4096,4096));
    CHECK(nvmtl_alias_types(6,3,4096,4096) == 2);
    CHECK(!nvmtl_private_cache(1,1) && nvmtl_private_cache(1,0));
    CHECK(nvmtl_upload_writer(1) && !nvmtl_upload_writer(0));
    CHECK(nvmtl_shared_sync(1,1) && !nvmtl_shared_sync(0,1));
    CHECK(nvmtl_owns_alias(0,1) && !nvmtl_owns_alias(1,1) && !nvmtl_owns_alias(0,0));
    uint64_t out[] = {0,0x100000009ull};
    CHECK(!nvmtl_pending_seq(1,out) && nvmtl_pending_seq(2,out) == out[1]);
    setenv("NVMTL_NO_POOL_REUSE","1",1);
    setenv("NVMTL_FENCE_KEEP","0",1);
    writers(); negotiation(); faults(); puts("surf_share_uma PASS");
} return 0; }
