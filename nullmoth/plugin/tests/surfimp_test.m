// Build like mipmap_range_test.m. Real IOSurface pages with stubbed Vulkan entry points.
#import <NVMTLDevice.m>
#include <stdlib.h>
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); abort(); } } while (0)

// The cache only retains, counts and releases these stand-ins.
static IOSurfaceRef token(void) {
    return (IOSurfaceRef)CFDataCreateMutable(NULL, 0);
}

static _Atomic unsigned imports, frees, probes;
static _Atomic bool ready, pauseImports;
static dispatch_semaphore_t entered, proceed;
static void fake_vk(void) {
    g_state = 1; g_dev = (VkDevice)1; g_integrated = true; g_vendor = 0x8086;
    g_host_import = 1; g_host_align = 4096;
    g_memp.memoryTypeCount = 1;
    g_memp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
static VkResult properties(VkDevice d, VkExternalMemoryHandleTypeFlagBits t, const void *p, VkMemoryHostPointerPropertiesEXT *out) {
    (void)d; (void)t; CHECK(p); out->memoryTypeBits = 1; return VK_SUCCESS;
}
static VkResult create(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) {
    (void)d; (void)a; CHECK(i->size);
    *b = (VkBuffer)(uintptr_t)(1 + atomic_fetch_add(&imports, 1));
    if (pauseImports) {
        dispatch_semaphore_signal(entered);
        CHECK(!dispatch_semaphore_wait(proceed, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)));
    }
    return VK_SUCCESS;
}
static void requirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) {
    (void)d; CHECK(b); *r = (VkMemoryRequirements){4096,4096,1};
}
static VkResult allocate(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    (void)d; (void)a; CHECK(i->pNext); *m = (VkDeviceMemory)1; return VK_SUCCESS;
}
static VkResult bind_buffer(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
    (void)d; CHECK(b && m && !off); return VK_SUCCESS;
}
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)a; CHECK(b); }
static void release_mem(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)d; (void)a; CHECK(m); frees++; }
static VkResult status(VkDevice d, VkFence f) { (void)d; CHECK(f); probes++; return ready ? VK_SUCCESS : VK_NOT_READY; }
static PFN_vkVoidFunction proc(VkDevice d, const char *name) {
    (void)d; CHECK(!strcmp(name,"vkGetFenceStatus")); return (PFN_vkVoidFunction)status;
}
static VkResult wait_fence(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    (void)d; (void)all; (void)timeout; CHECK(n == 1 && *f && ready); return VK_SUCCESS;
}
static VkResult reset(VkDevice d, uint32_t n, const VkFence *f) { (void)d; CHECK(n && *f); return VK_SUCCESS; }
static void wait_empty_reaped(unsigned long long want_reaped) {
    for (int i = 0; i < 500; ++i) {
        os_unfair_lock_lock(&g_surfimp_lock);
        bool empty = !g_surfimp[0].surf && !g_si_retiring && !g_surfimp_inflight_bytes;
        os_unfair_lock_unlock(&g_surfimp_lock);
        if (empty && atomic_load(&g_au_reaped) >= want_reaped) return;
        usleep(10000);
    }
    CHECK(false);
}
static void lifecycle(void) {
    pthread_once(&g_vk_once, fake_vk);
    pvkGetMemoryHostPointerPropertiesEXT = properties; pvkCreateBuffer = create;
    pvkGetBufferMemoryRequirements = requirements; pvkAllocateMemory = allocate;
    pvkBindBufferMemory = bind_buffer; pvkDestroyBuffer = destroy; pvkFreeMemory = release_mem;
    pvkGetDeviceProcAddr = proc; pvkWaitForFences = wait_fence; pvkResetFences = reset;
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@32, (id)kIOSurfaceHeight:@32, (id)kIOSurfaceBytesPerElement:@4 });
    CHECK(s);
    nvmtl_surfimp *e = nvmtl_surfimp_get(s, false);
    CHECK(e && g_si.strict);
    nvmtl_surfimp_put(e);
    nvmtl_surfimp_trim(true);
    CHECK(imports == 1 && frees == 1);
    entered = dispatch_semaphore_create(0); proceed = dispatch_semaphore_create(0);
    dispatch_group_t group = dispatch_group_create();
    for (int pressure = 0; pressure <= 1; ++pressure) {
        pauseImports = true;
        nvmtl_surfimp *results[2] = {0};
        nvmtl_surfimp **out = results;
        for (int i = 0; i < 2; ++i)
            dispatch_group_async(group, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                out[i] = nvmtl_surfimp_get(s, false);
            });
        for (int i = 0; i < 2; ++i)
            CHECK(!dispatch_semaphore_wait(entered, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)));
        if (pressure) nvmtl_surfimp_trim(true);
        dispatch_semaphore_signal(proceed); dispatch_semaphore_signal(proceed);
        CHECK(!dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)));
        pauseImports = false;
        CHECK(results[0] == results[1]);
        if (pressure) CHECK(!results[0]);
        else {
            CHECK(results[0] && results[0]->busy == 2 && imports == frees + 1);
            nvmtl_surfimp_put(results[0]); nvmtl_surfimp_put(results[1]);
            nvmtl_surfimp_trim(true);
        }
        wait_empty_reaped(0); CHECK(imports == frees);
    }
    // Hold the image and surface through completion, with no further submission.
    for (int mode = 0; mode < 3; ++mode) @autoreleasepool {
        ready = false; probes = 0;
        e = nvmtl_surfimp_get(s, false);
        CHECK(e);
        NVMTLTexture *alias = [NVMTLTexture new];
        alias->_parent = [NVMTLTexture new];
        alias->_parent->_surf = (IOSurfaceRef)CFRetain(s);
        alias->_parent->_surfOwned = YES;
        nvmtl_asyncup *au = calloc(1, sizeof *au);
        CHECK(au);
        au->img = [alias nvi]; au->rel = nvmtl_surfin_release; au->relctx = e;
        au->infl.c = &au->cb; au->infl.fence = (VkFence)1; au->infl.gen = g_loss_gen;
        nvmtl_asyncup_publish(au);
        if (mode == 1) nvmtl_surfimp_trim(true);
        else if (!mode) {
            for (int i = 0; i < 150 && !probes; ++i) usleep(10000);
            CHECK(probes);
        }
        ready = true;
        if (mode == 2) nvmtl_surfimp_trim(true);
        wait_empty_reaped((unsigned long long)mode + 1);
        CHECK(![alias nvi]->up_token && imports == frees && atomic_load(&g_au_reaped) == (unsigned long long)mode + 1);
        CHECK(alias->_parent->_surf == s);
    }
    // Device loss while an async upload is pending: destroying the root image must detach au->img so reaping never UAFs,
    // and timer trim must stop re-arming once the backend is permanently lost.
    {
        ready = false;
        unsigned long long reaped_before = atomic_load(&g_au_reaped);
        e = nvmtl_surfimp_get(s, false);
        CHECK(e);
        nvmtl_asyncup *au = calloc(1, sizeof *au);
        CHECK(au);
        @autoreleasepool {
            NVMTLTexture *root = [NVMTLTexture new];
            root->_i.img = (void *)1;
            au->img = &root->_i; au->rel = nvmtl_surfin_release; au->relctx = e;
            au->infl.c = &au->cb; au->infl.fence = (VkFence)1; au->infl.gen = g_loss_gen;
            nvmtl_asyncup_publish(au);
            CHECK(root->_i.up_token == (uint64_t)(uintptr_t)au && atomic_load(&g_au_pending));
            g_state = -1;
            nvmtl_vk_image_destroy(&root->_i);
            CHECK(au->img == NULL && !au->listed && !root->_i.up_token && !atomic_load(&g_au_pending));
        }
        // Trigger timer and pressure trim after root has been freed and fence signaled; must be a safe no-op and not re-arm.
        ready = true;
        nvmtl_vk_asyncup_reap();
        nvmtl_surfimp_trim(false);
        os_unfair_lock_lock(&g_surfimp_lock);
        bool armed_after_loss = g_si_armed;
        os_unfair_lock_unlock(&g_surfimp_lock);
        CHECK(!armed_after_loss && atomic_load(&g_au_reaped) == reaped_before);
        nvmtl_surfimp_trim(true);
        free(au);
        // Restore backend state and release the retained busy entry for the next test.
        g_state = 1;
        nvmtl_surfimp_put(e);
        nvmtl_surfimp_trim(true);
        wait_empty_reaped(reaped_before);
        CHECK(imports == frees);
    }
    // Concurrent replaceRegion consumption vs background reap (no unlocked read of img->up_token).
    {
        ready = false;
        e = nvmtl_surfimp_get(s, false);
        CHECK(e);
        nvk_image img = {0};
        nvk_image *pimg = &img;
        nvmtl_asyncup *au = calloc(1, sizeof *au);
        CHECK(au);
        au->img = pimg; au->rel = nvmtl_surfin_release; au->relctx = e;
        au->infl.c = &au->cb; au->infl.fence = (VkFence)1; au->infl.gen = g_loss_gen;
        nvmtl_asyncup_publish(au);
        ready = true;
        dispatch_group_t cg = dispatch_group_create();
        dispatch_group_async(cg, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            nvmtl_vk_asyncup_reap();
        });
        dispatch_group_async(cg, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            const uint64_t prior = nvmtl_asyncup_take(pimg);
            nvmtl_up_state upst = { prior };
            uint64_t finish_first = 0;
            (void)nvmtl_up_before_upload(&upst, 0, &finish_first);
            if (finish_first) nvmtl_asyncup_finish(finish_first);
        });
        CHECK(!dispatch_group_wait(cg, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)));
        nvmtl_surfimp_trim(true);
        wait_empty_reaped(atomic_load(&g_au_reaped));
        CHECK(!img.up_token && imports == frees);
    }
    // A failed unbind leaves a permanent charge and retain until process exit.
    CFIndex refs = CFGetRetainCount(s);
    e = nvmtl_surfimp_get(s, false);
    CHECK(e);
    size_t charge = e->bytes;
    nvmtl_surfimp_put(e);
    g_state = -1;
    nvmtl_surfimp_trim(true);
    CHECK(g_si_retiring == charge && CFGetRetainCount(s) == refs + 1 && imports == frees + 1);
    CFRelease(s);
}

int main(void) {
    @autoreleasepool {
        g_si = nvmtl_surfimp_config(false, "WindowServer");
        CHECK(!g_si.strict && g_si.effectiveSlots == 16 && g_si.wiredBudget == 768 << 20);
        g_si = nvmtl_surfimp_config(true, "WindowServer");
        CHECK(g_si.strict && g_si.effectiveSlots == 32 && g_si.wiredBudget == 384 << 20);
        g_si = nvmtl_surfimp_config(true, "WebKit.GPU");
        CHECK(g_si.strict && g_si.effectiveSlots == 16 && g_si.wiredBudget == 128 << 20);
        CHECK(g_si.idleNs == 2 * NSEC_PER_SEC && g_si.lastNs == NSEC_PER_SEC / 4);

        // Keep each successful miss outstanding until every contender has tried.
        dispatch_apply(8, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^(size_t i) {
            (void)i;
            nvmtl_surfimp_batch dead;
            int nd = 0;
            os_unfair_lock_lock(&g_surfimp_lock);
            nvmtl_surfimp_reserve(64 << 20, dead, &nd);
            os_unfair_lock_unlock(&g_surfimp_lock);
            CHECK(!nd);
        });
        CHECK(g_surfimp_inflight_bytes == g_si.wiredBudget && g_si_stats.refuse_budget == 6);
        g_surfimp_inflight_bytes = 0;
        nvmtl_surfimp_batch dead;
        int nd = 0;
        for (unsigned i = 0; i < g_si.effectiveSlots; i++) g_surfimp[i].busy = 1;
        CHECK(!nvmtl_surfimp_reserve(1, dead, &nd) && g_si_stats.refuse_busy == 1);
        memset(g_surfimp, 0, sizeof g_surfimp);
        nvmtl_surfimp *e = g_surfimp;
        e->surf = token();
        e->bytes = g_si.wiredBudget;
        e->hb.buf = (void *)1;
        CHECK(nvmtl_surfimp_reserve(1, dead, &nd) && nd == 1 && g_si_stats.drop_bytes == 1);
        CHECK(g_si_retiring == g_si.wiredBudget && !nvmtl_surfimp_reserve(1, dead + 1, &(int){0}));
        CFRelease(dead[0].surf);
        g_surfimp_inflight_bytes = g_si_retiring = 0;

        e->surf = token();
        e->used = 100;
        CHECK(!nvmtl_surfimp_expired(e, 99));
        CHECK(!nvmtl_surfimp_expired(e, 100 + g_si.lastNs - 1));
        CHECK(nvmtl_surfimp_expired(e, 100 + g_si.lastNs) && g_si_stats.drop_last == 1);
        e->busy = 2;
        e[1].surf = token();
        nvmtl_surfimp_trim(true);
        CHECK(!e[1].surf && e->dropOnPut && g_si_stats.drop_pressure == 1);
        nvmtl_surfimp_put(e);
        CHECK(e->surf && e->busy == 1);
        // No dispatch worker may outlive the synthetic policy. The real
        // dropOnPut handoff is exercised after dispatch_once in lifecycle().
        nvmtl_surfimp_take(e, dead, &(int){0});
        CHECK(nvmtl_surfimp_free(dead, 1));

        lifecycle();
        puts("surfimp_test: PASS");
    }
}
