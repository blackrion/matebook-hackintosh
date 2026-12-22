// From plugin/: clang -fobjc-arc -Wall -Wextra -Werror -isystem . -isystem ../../external/Vulkan-Headers/include
//   tests/placed_no_ccs_test.m -framework Foundation -framework Metal -framework IOSurface -framework IOKit
//   -framework CoreFoundation -o /tmp/placed_no_ccs_test
// Compile the driver as a system include to keep its existing diagnostics separate from this test.
#import <NVMTLDevice.m>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <unistd.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static _Thread_local unsigned creates, binds, views;
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned destroys, mem_frees;
static VkBuffer destroyed_bufs[16];
static VkDeviceMemory freed_mems[16];
static VkDeviceMemory g_stall_mem;
static _Atomic int g_stall_entered;
static _Atomic int g_stall_release;
static _Atomic int g_stall_finished;
static _Thread_local VkImageCreateFlags last_img_flags;
static _Thread_local VkImageUsageFlags last_img_usage;
static _Thread_local VkImageUsageFlags last_view_uci_usage;
static _Thread_local int last_view_had_uci;
static int stub_expect_alias_for_placed;
static _Atomic int g_gipa_calls;
static _Atomic int g_3d_fail_mode;

static void fake_init(void) { g_state = 1; g_dev = (VkDevice)(uintptr_t)0x1234; }

static void reset_handle_log(void)
{
    pthread_mutex_lock(&g_log_lock);
    destroys = 0; mem_frees = 0;
    memset(destroyed_bufs, 0, sizeof destroyed_bufs);
    memset(freed_mems, 0, sizeof freed_mems);
    pthread_mutex_unlock(&g_log_lock);
}
static int saw_destroyed_buf(VkBuffer b)
{
    pthread_mutex_lock(&g_log_lock);
    int found = 0;
    for (unsigned i = 0; i < destroys && i < 16; ++i) if (destroyed_bufs[i] == b) { found = 1; break; }
    pthread_mutex_unlock(&g_log_lock);
    return found;
}
static int saw_freed_mem(VkDeviceMemory m)
{
    pthread_mutex_lock(&g_log_lock);
    int found = 0;
    for (unsigned i = 0; i < mem_frees && i < 16; ++i) if (freed_mems[i] == m) { found = 1; break; }
    pthread_mutex_unlock(&g_log_lock);
    return found;
}

static void formats(VkPhysicalDevice dev, VkFormat fmt, VkFormatProperties2 *p)
{
    (void)dev;
    VkFormatProperties3 *props = p->pNext;
    CHECK(props->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
    if (fmt == VK_FORMAT_R8_UNORM) props->optimalTilingFeatures = VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT_EXT;
}

static VkResult create_image(VkDevice dev, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    (void)dev; (void)a;
    ++creates;
    last_img_flags = ci->flags;
    last_img_usage = ci->usage;
    bool placed = (ci->flags & VK_IMAGE_CREATE_ALIAS_BIT) != 0;
    CHECK(ci->tiling == VK_IMAGE_TILING_OPTIMAL);
    if (stub_expect_alias_for_placed) {
        CHECK(!!(ci->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT) == placed);
    }
    *out = (VkImage)(uintptr_t)(placed ? 1 : 2);
    return VK_SUCCESS;
}

static void requirements(VkDevice dev, VkImage image, VkMemoryRequirements *mr)
{
    (void)dev;
    bool placed = (uintptr_t)image == 1;
    mr->size = placed ? 4096 : 8192;
    mr->alignment = placed ? 4096 : 65536;
    mr->memoryTypeBits = 0x7;
}

static VkResult bind_image_mem(VkDevice dev, VkImage im, VkDeviceMemory mem, VkDeviceSize off)
{
    (void)dev; (void)im; (void)mem; (void)off;
    ++binds;
    return VK_SUCCESS;
}

static VkResult create_image_view(VkDevice dev, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out)
{
    (void)dev; (void)a;
    ++views;
    const VkImageViewUsageCreateInfo *uci = (const VkImageViewUsageCreateInfo *)ci->pNext;
    last_view_had_uci = (uci && uci->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) ? 1 : 0;
    last_view_uci_usage = last_view_had_uci ? uci->usage : 0;
    if (ci->format == VK_FORMAT_R8G8B8A8_SRGB) {
        CHECK(last_view_had_uci && !(uci->usage & (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT)));
        CHECK(!!(uci->usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) == nvmtl_fbfetch_on());
    }
    *out = (VkImageView)(uintptr_t)0x5678;
    return VK_SUCCESS;
}

static void destroy_image(VkDevice dev, VkImage im, const VkAllocationCallbacks *a)
{ (void)dev; (void)im; (void)a; }
static void destroy_view(VkDevice dev, VkImageView v, const VkAllocationCallbacks *a)
{ (void)dev; (void)v; (void)a; }
static void destroy_buffer(VkDevice dev, VkBuffer b, const VkAllocationCallbacks *a)
{
    (void)dev; (void)a;
    pthread_mutex_lock(&g_log_lock);
    if (destroys < 16) destroyed_bufs[destroys] = b;
    ++destroys;
    pthread_mutex_unlock(&g_log_lock);
}
static void free_memory(VkDevice dev, VkDeviceMemory m, const VkAllocationCallbacks *a)
{
    (void)dev; (void)a;
    if (g_stall_mem && m == g_stall_mem) {
        atomic_store(&g_stall_entered, 1);
        while (!atomic_load(&g_stall_release)) usleep(1000);
        atomic_store(&g_stall_finished, 1);
    }
    pthread_mutex_lock(&g_log_lock);
    if (mem_frees < 16) freed_mems[mem_frees] = m;
    ++mem_frees;
    pthread_mutex_unlock(&g_log_lock);
}
static void *thread_impc_expire(void *arg)
{
    char *ptr = (char *)arg;
    nvk_buffer out = {0};
    (void)nvmtl_impc_take(ptr + 4096, 4096, &out);
    return NULL;
}

static VkResult stub_img_fmt_props2(VkPhysicalDevice pd, const VkPhysicalDeviceImageFormatInfo2 *in, VkImageFormatProperties2 *out)
{
    (void)pd; (void)in; (void)out;
    return atomic_load(&g_3d_fail_mode) ? VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS;
}
static void storage_props(VkPhysicalDevice dev, VkFormat fmt, VkFormatProperties *out)
{
    (void)dev;
    if (fmt == VK_FORMAT_R8G8B8A8_UNORM || fmt == VK_FORMAT_R8_UNORM) out->optimalTilingFeatures = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
}
static PFN_vkVoidFunction stub_gipa(VkInstance inst, const char *name)
{
    (void)inst;
    if (!strcmp(name, "vkGetPhysicalDeviceFormatProperties")) return (PFN_vkVoidFunction)storage_props;
    if (!strcmp(name, "vkGetPhysicalDeviceImageFormatProperties2")) {
        atomic_fetch_add(&g_gipa_calls, 1);
        usleep(10000);
        return (PFN_vkVoidFunction)stub_img_fmt_props2;
    }
    return NULL;
}
static void *thread_3d_slice(void *arg)
{
    int *res = (int *)arg;
    *res = nvmtl_vk_3d_slice_ok(VK_FORMAT_R8_UNORM,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT,
        VK_IMAGE_CREATE_ALIAS_BIT);
    return NULL;
}

static VkResult alloc_image(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    (void)d; (void)i; (void)a; *m = (VkDeviceMemory)1; return VK_SUCCESS;
}
static VkResult command_pool(VkDevice d, const VkCommandPoolCreateInfo *i, const VkAllocationCallbacks *a, VkCommandPool *m) {
    (void)d; (void)i; (void)a; *m = (VkCommandPool)1; return VK_SUCCESS;
}
static void surface_views(void) {
    g_integrated = true; g_vendor = 0x8086;
    g_memp.memoryTypeCount = 1;
    g_memp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    pvkAllocateMemory = alloc_image;
    pvkCreateCommandPool = command_pool;
    setenv("NVMTL_NO_SURFACE_SHARE", "1", 1);
    for (int fetch = 0; fetch < 2; ++fetch) @autoreleasepool {
        g_fbfetch_on = fetch;
        IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)@{
            (id)kIOSurfaceWidth:@32, (id)kIOSurfaceHeight:@32, (id)kIOSurfaceBytesPerElement:@4 });
        CHECK(surface);
        // The helper only needs the device monitor. Avoid an uninitialized Metal superclass.
        SEL selector = @selector(nvmtlNewSurfaceTexture:surface:plane:cache:pool:retired:);
        typedef id (*Wrap)(id, SEL, MTLTextureDescriptor *, IOSurfaceRef, NSUInteger, NSMapTable *, NVSurfPool *, NSMutableArray *);
        Wrap wrap = (Wrap)class_getMethodImplementation([NVMTLDevice class], selector);
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB width:32 height:32 mipmapped:NO];
        NSMapTable *cache = [NSMapTable strongToWeakObjectsMapTable];
        NVSurfPool *pool = [[NVSurfPool alloc] initWithProcess:"test"];
        NSMutableArray *dead = [NSMutableArray new];
        __weak NVMTLTexture *root;
        __weak NVMTLTexture *first;
        @autoreleasepool {
            d.usage = MTLTextureUsageShaderRead;
            NVMTLTexture *r = wrap(cache, selector, d, surface, 0, cache, pool, dead);
            CHECK(r && r->_parent && !r->_stex);
            first = r; root = r->_parent;
            CHECK(r->_parent->_i.storage == 2 && pool->liveBytes > r->_parent->_i.alloc);
        }
        CHECK(!first && root);
        d.usage = MTLTextureUsageShaderWrite;
        NVMTLTexture *w = wrap(cache, selector, d, surface, 0, cache, pool, dead);
        CHECK(w && w->_parent == root && !w->_stex && pool->hits == 1);
        NVMTLTexture *u = (id)[w newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
        CHECK(u && u->_stex && [u nvi]->storage == 2);
        CHECK((last_view_had_uci ? last_view_uci_usage : [u nvi]->usage) & VK_IMAGE_USAGE_STORAGE_BIT);
        // R8_SRGB root also reserves R8_UNORM view storage when R8_UNORM supports storage.
        {
            IOSurfaceRef r8s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
                (id)kIOSurfaceWidth:@32, (id)kIOSurfaceHeight:@32, (id)kIOSurfaceBytesPerElement:@1 });
            CHECK(r8s);
            MTLTextureDescriptor *rd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm_sRGB width:32 height:32 mipmapped:NO];
            rd.usage = MTLTextureUsageShaderRead;
            NVMTLTexture *r8r = wrap(cache, selector, rd, r8s, 0, cache, pool, dead);
            CHECK(r8r && r8r->_parent && !r8r->_stex && r8r->_parent->_i.storage == 2);
            NVMTLTexture *r8u = (id)[r8r newTextureViewWithPixelFormat:MTLPixelFormatR8Unorm];
            CHECK(r8u && r8u->_stex && [r8u nvi]->storage == 2);
            CHECK((last_view_had_uci ? last_view_uci_usage : [r8u nvi]->usage) & VK_IMAGE_USAGE_STORAGE_BIT);
            CFRelease(r8s);
        }
        // Recreate the same kind of view on both discrete migration paths.
        g_integrated = false;
        g_memp.memoryTypeCount = 2;
        g_memp.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        for (int migrate = 0; migrate < 2; ++migrate) {
            nvk_image im = *[u nvi], old = {0};
            im.img = (void *)1; im.mem = im.view = NULL; im.sysmem = 0;
            im.usage |= VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT;
            im.layout = VK_IMAGE_LAYOUT_UNDEFINED;
            unsigned before = views;
            if (migrate) {
                CHECK(!nvmtl_vk_image_migrate(&im, 1, 0, &old));
                nvmtl_vk_image_free_backing(&old);
            } else CHECK(!nvmtl_vk_image_reback(&im, 1, 0));
            CHECK(views == before + 1 && last_view_had_uci);
            CHECK(last_view_uci_usage == (last_img_usage & ~(VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT)));
            nvmtl_vk_image_free_backing(&im);
        }
        g_integrated = true;
        CFRelease(surface);
    }
}
static void concurrent_accounting(void) {
    const uint64_t made = g_img_made, gone = g_img_gone, v = g_vram_bytes, sys = g_sys_bytes;
    const size_t bytes = g_alloc_bytes;
    const uint64_t va = g_img_align, sa = g_sys_align;
    dispatch_group_t group = dispatch_group_create();
    dispatch_queue_t queue = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
    dispatch_apply(512, DISPATCH_APPLY_AUTO, ^(size_t n) {
        nvk_image image = { .img = (void *)1, .mem = (void *)1, .alloc = 4096, .sysmem = n & 1 };
        if (n & 1) {
            CHECK(!nvmtl_vk_image_create_typed(32, 32, VK_FORMAT_R8G8B8A8_SRGB, 4, 0, 1, 1, 2, 1, 0, &image));
        } else nvmtl_commit_image(&image); // also exercise the discrete accounting branch
        dispatch_group_async(group, queue, ^{
            nvk_image retired = image;
            nvmtl_vk_image_destroy_now(&retired);
        });
        uint64_t a, b;
        nvmtl_vk_mem_split(&a, &b);
        nvmtl_vk_vram_budget(&a, &b, NULL);
        nvmtl_vk_counts(NULL, NULL, &a, &b, NULL);
    });
    CHECK(!dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)));
    CHECK(g_img_made == made + 512 && g_img_gone == gone + 512);
    CHECK(g_img_align == va && g_sys_align == sa);
    CHECK(g_vram_bytes == v && g_sys_bytes == sys && bytes == g_alloc_bytes);
}

int main(void)
{
    pthread_once(&g_vk_once, fake_init);
    unsetenv("NVMTL_PLACED_NO_CCS");
    unsetenv("NVMTL_NO_SIZEQUERY_CACHE");

    // 0. Cold-start concurrent 3D slice probe BEFORE any other call warms nvmtl_fbfetch_on()!
    // Tests both pthread_once(g_3d_slice_gif) and pthread_once(g_fbfetch_once) + atomic said++ under TSan.
    g_vendor = 0x8086;
    pvkGetInstanceProcAddr = stub_gipa;
    {
        pthread_t th[4];
        int th_res[4] = {0, 0, 0, 0};
        atomic_store(&g_3d_fail_mode, 0);
        for (int i = 0; i < 4; ++i) CHECK(pthread_create(&th[i], NULL, thread_3d_slice, &th_res[i]) == 0);
        for (int i = 0; i < 4; ++i) { CHECK(pthread_join(th[i], NULL) == 0); CHECK(th_res[i] == 1); }
        CHECK(atomic_load(&g_gipa_calls) == 1);

        // Concurrent failure branch (exercises atomic said++ logging limit)
        atomic_store(&g_3d_fail_mode, 1);
        for (int i = 0; i < 4; ++i) CHECK(pthread_create(&th[i], NULL, thread_3d_slice, &th_res[i]) == 0);
        for (int i = 0; i < 4; ++i) { CHECK(pthread_join(th[i], NULL) == 0); CHECK(th_res[i] == 0); }
    }

    // 1. Platform & env gating (BMG discrete OFF, Intel integrated ON, explicit overrides)
    g_vendor = 0x8086;
    g_integrated = false;
    CHECK(!nvmtl_vk_placed_requested());
    setenv("NVMTL_PLACED_NO_CCS", "1", 1);
    CHECK(nvmtl_vk_placed_requested());
    CHECK(nvmtl_host_stage_policy(NULL, false));
    CHECK(!nvmtl_host_stage_policy("0", false));
    CHECK(nvmtl_host_stage_policy("1", true));
    g_integrated = true;
    unsetenv("NVMTL_HOST_STAGE");
    CHECK(!nvmtl_host_stage_on());
    setenv("NVMTL_PLACED_NO_CCS", "0", 1);
    CHECK(!nvmtl_vk_placed_requested());
    unsetenv("NVMTL_PLACED_NO_CCS");
    CHECK(nvmtl_vk_placed_requested());
    g_vendor = 0x1002;
    CHECK(!nvmtl_vk_placed_requested());

    // 2. Placed color flags & format feature gating
    VkImageCreateInfo ci = { .format = VK_FORMAT_R8G8_UNORM };
    nvmtl_vk_placed_color(&ci);
    CHECK(!ci.flags && !ci.usage);
    g_placed_no_ccs = true;
    g_placed_format_props = formats;
    nvmtl_vk_placed_color(&ci);
    CHECK(ci.flags == VK_IMAGE_CREATE_ALIAS_BIT && !ci.usage);

    // 3. View guard strips HOST_TRANSFER on cross-format views and preserves same-format views
    nvk_image img = { .mtl_type = 2, .fmt = VK_FORMAT_R8_UNORM, .vkflags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                      .usage = VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT | VK_IMAGE_USAGE_SAMPLED_BIT };
    VkImageViewUsageCreateInfo uci;
    CHECK(nvmtl_vk_view_guard(&img, img.fmt, 0, VK_IMAGE_VIEW_TYPE_2D, 1, &uci, "same") == 0);
    CHECK(nvmtl_vk_view_guard(&img, VK_FORMAT_R8_UINT, 0, VK_IMAGE_VIEW_TYPE_2D, 1, &uci, "cross") == 1);
    CHECK(uci.usage == VK_IMAGE_USAGE_SAMPLED_BIT);
    img.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    CHECK(nvmtl_vk_view_guard(&img, VK_FORMAT_R8_UINT, 1, VK_IMAGE_VIEW_TYPE_2D, 1, &uci, "a8") == 1);
    CHECK(uci.usage == VK_IMAGE_USAGE_SAMPLED_BIT);

    img.fmt = VK_FORMAT_R8G8B8A8_SRGB;
    img.storage = 2;
    img.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    CHECK(nvmtl_vk_view_guard(&img, img.fmt, 0, VK_IMAGE_VIEW_TYPE_2D, 1, &uci, "sRGB") == 1);
    CHECK(uci.usage == (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        (nvmtl_fbfetch_on() ? VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT : 0)));
    CHECK(nvmtl_vk_view_guard(&img, VK_FORMAT_R8G8B8A8_UNORM, 0, VK_IMAGE_VIEW_TYPE_2D, 1, &uci, "UNORM") == 1);
    CHECK(uci.usage & VK_IMAGE_USAGE_STORAGE_BIT);

    pvkCreateImageView = create_image_view;
    pvkDestroyImageView = destroy_view;
    void *view = NULL;
    const uint8_t swz[] = {4, 3, 2, 5};
    const int originalFetch = g_fbfetch_on;
    for (g_fbfetch_on = 0; g_fbfetch_on <= 1; ++g_fbfetch_on) {
        CHECK(!nvmtl_vk_image_view_create_ex(&img, img.fmt, 0, 0, 1, &view));
        CHECK(last_view_had_uci && !(last_view_uci_usage & (VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT | VK_IMAGE_USAGE_STORAGE_BIT)));
        CHECK(!nvmtl_vk_image_view_create_range_swz(&img, img.fmt, 0, 0, 1, 0, 1, 2, swz, &view));
        CHECK(last_view_had_uci && !(last_view_uci_usage & (VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT | VK_IMAGE_USAGE_STORAGE_BIT)));
        CHECK(!nvmtl_vk_image_view_create_ex(&img, VK_FORMAT_R8G8B8A8_UNORM, 0, 0, 1, &view));
        CHECK(last_view_uci_usage & VK_IMAGE_USAGE_STORAGE_BIT);
        CHECK(!!(last_view_uci_usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) == g_fbfetch_on);
    }
    g_fbfetch_on = originalFetch;
    views = 0;

    // 4. MTL (g_placed_no_ccs=true): sizequery isolates placed vs non-placed & matches placed creation
    pvkCreateImage = create_image;
    pvkDestroyImage = destroy_image;
    pvkGetImageMemoryRequirements = requirements;
    pvkBindImageMemory = bind_image_mem;
    stub_expect_alias_for_placed = 1;
    for (int i = 0; i < 2; ++i) {
        size_t size = 0, align = 0;
        CHECK(!nvmtl_vk_image_size_align(64, 64, VK_FORMAT_R8_UNORM, 1, 2, 1, 0, 0, &size, &align));
        CHECK(size == 4096 && align == 4096);
        CHECK(!nvmtl_vk_image_size_align_ex(64, 64, VK_FORMAT_R8_UNORM, 1, 2, 1, 0, 0, &size, &align, 0));
        CHECK(size == 8192 && align == 65536);
    }
    CHECK(creates == 2);
    size_t depthSize = 0, depthAlign = 0;
    CHECK(!nvmtl_vk_image_size_align(64, 64, VK_FORMAT_D32_SFLOAT, 1, 2, 1, 1, 0, &depthSize, &depthAlign));
    CHECK(depthSize == 8192 && depthAlign == 65536);

    // Exercise actual placed image creation + cross-format view creation
    nvk_heap heap = { .mem = (VkDeviceMemory)(uintptr_t)0x9000, .size = 65536, .memtype = 0 };
    nvk_image placedImg = {0};
    CHECK(nvmtl_vk_image_create_typed_placed(64, 64, VK_FORMAT_R8_UNORM, 1, 0, 1, 0, 2, 1, &heap, 0, &placedImg) == 0);
    CHECK((last_img_flags & VK_IMAGE_CREATE_ALIAS_BIT) != 0);
    CHECK((last_img_usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT) != 0);
    CHECK(binds == 1 && views == 1);
    CHECK(nvmtl_vk_image_placed_fits(&placedImg, 4096) == 1);
    void *crossView = NULL;
    CHECK(nvmtl_vk_image_view_create_ex(&placedImg, VK_FORMAT_R8_UINT, 0, 0, 1, &crossView) == 0);
    CHECK(last_view_had_uci == 1 && (last_view_uci_usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT) == 0);
    nvmtl_vk_image_view_destroy(crossView);
    nvmtl_vk_image_destroy_now(&placedImg);

    // 5. BMG (g_placed_no_ccs=false): placed and non-placed share the same sizequery cache entry
    g_placed_no_ccs = false;
    stub_expect_alias_for_placed = 0;
    unsigned before_bmg = creates;
    {
        size_t s1 = 0, a1 = 0, s2 = 0, a2 = 0;
        CHECK(!nvmtl_vk_image_size_align(128, 128, VK_FORMAT_R8_UNORM, 1, 2, 1, 0, 0, &s1, &a1));
        CHECK(!nvmtl_vk_image_size_align_ex(128, 128, VK_FORMAT_R8_UNORM, 1, 2, 1, 0, 0, &s2, &a2, 0));
        CHECK(creates == before_bmg + 1);
        CHECK(s1 == 8192 && a1 == 65536 && s2 == s1 && a2 == a1);
    }

    // 6. _hostDealloc tests: direct import, Managed shadow import, overlapping impc eviction, g_state!=1
    setenv("NVMTL_IMPORT_CACHE", "1", 1);
    pvkDestroyBuffer = destroy_buffer;
    pvkFreeMemory = free_memory;
    static char direct_bytes[8192] __attribute__((aligned(4096)));
    static char shadow_bytes[4096] __attribute__((aligned(4096)));
    __block unsigned calls = 0;

    // 6a. Pre-populate overlapping 4096-byte cached import at direct_bytes, then free 8192-byte NoCopy buffer.
    // Both the current buffer and the overlapping cached import MUST be destroyed before _hostDealloc runs.
    reset_handle_log();
    {
        nvk_buffer cached = {0};
        cached.buf = (VkBuffer)(uintptr_t)0x301;
        cached.mem = (VkDeviceMemory)(uintptr_t)0x401;
        cached.map = direct_bytes;
        cached.size = 4096;
        cached.imported = 1;
        CHECK(nvmtl_impc_put(&cached) == 1);
        CHECK(g_nimpc == 1);
    }
    @autoreleasepool {
        NVMTLBuffer *b = [NVMTLBuffer new];
        b->_b.buf = (VkBuffer)(uintptr_t)0x101;
        b->_b.mem = (VkDeviceMemory)(uintptr_t)0x201;
        b->_b.map = direct_bytes;
        b->_b.size = sizeof direct_bytes;
        b->_b.imported = 1;
        b->_aliased = YES;
        b->_hostDealloc = ^(void *ptr, NSUInteger len) {
            CHECK(saw_destroyed_buf((VkBuffer)(uintptr_t)0x101));
            CHECK(saw_freed_mem((VkDeviceMemory)(uintptr_t)0x201));
            CHECK(saw_destroyed_buf((VkBuffer)(uintptr_t)0x301));
            CHECK(saw_freed_mem((VkDeviceMemory)(uintptr_t)0x401));
            CHECK(g_nimpc == 0);
            CHECK(ptr == direct_bytes && len == sizeof direct_bytes);
            ++calls;
        };
    }
    CHECK(calls == 1);

    // 6b. BMG Managed NoCopy shadow import: assert exact shadow handle freed & not cached before callback
    reset_handle_log();
    @autoreleasepool {
        NVMTLBuffer *b = [NVMTLBuffer new];
        b->_b.buf = (VkBuffer)(uintptr_t)0x102;
        b->_b.mem = (VkDeviceMemory)(uintptr_t)0x202;
        b->_b.map = NULL;
        b->_b.size = sizeof shadow_bytes;
        b->_b.imported = 0;
        b->_shadow.buf = (VkBuffer)(uintptr_t)0x103;
        b->_shadow.mem = (VkDeviceMemory)(uintptr_t)0x203;
        b->_shadow.map = shadow_bytes;
        b->_shadow.size = sizeof shadow_bytes;
        b->_shadow.imported = 1;
        b->_aliased = YES;
        b->_hostDealloc = ^(void *ptr, NSUInteger len) {
            CHECK(saw_destroyed_buf((VkBuffer)(uintptr_t)0x103));
            CHECK(saw_freed_mem((VkDeviceMemory)(uintptr_t)0x203));
            CHECK(g_nimpc == 0);
            CHECK(ptr == shadow_bytes && len == sizeof shadow_bytes);
            ++calls;
        };
    }
    CHECK(calls == 2);

    // 6c. Backend unavailable (g_state != 1): destroy_uncached & destroy_body_ex return -1, _hostDealloc skipped
    reset_handle_log();
    g_state = -1;
    @autoreleasepool {
        NVMTLBuffer *b = [NVMTLBuffer new];
        b->_b.buf = (VkBuffer)(uintptr_t)0x104;
        b->_b.mem = (VkDeviceMemory)(uintptr_t)0x204;
        b->_b.map = direct_bytes;
        b->_b.size = 4096;
        b->_b.imported = 1;
        b->_aliased = YES;
        b->_hostDealloc = ^(void *ptr, NSUInteger len) {
            (void)ptr; (void)len;
            ++calls;
        };
    }
    CHECK(calls == 2 && destroys == 0 && mem_frees == 0);
    g_state = 1;

    // 6d. Concurrent impc expiry: evict_range MUST wait until in-flight pvkFreeMemory completes before _hostDealloc
    reset_handle_log();
    {
        nvk_buffer expired = {0};
        expired.buf = (VkBuffer)(uintptr_t)0x501;
        expired.mem = (VkDeviceMemory)(uintptr_t)0x601;
        expired.map = direct_bytes;
        expired.size = 4096;
        expired.imported = 1;
        CHECK(nvmtl_impc_put(&expired) == 1);
        // Backdate timestamp so nvmtl_impc_take expires it immediately
        pthread_mutex_lock(&g_impc_lock);
        CHECK(g_nimpc == 1);
        g_impc[0].at = 0;
        pthread_mutex_unlock(&g_impc_lock);
    }
    g_stall_mem = (VkDeviceMemory)(uintptr_t)0x601;
    atomic_store(&g_stall_entered, 0);
    atomic_store(&g_stall_release, 0);
    atomic_store(&g_stall_finished, 0);
    pthread_t exp_th;
    CHECK(pthread_create(&exp_th, NULL, thread_impc_expire, direct_bytes) == 0);
    while (!atomic_load(&g_stall_entered)) usleep(1000);
    // Start a delayed release of the stalled free so this thread's dealloc MUST block until it completes
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_MSEC),
                   dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        atomic_store(&g_stall_release, 1);
    });
    @autoreleasepool {
        NVMTLBuffer *b = [NVMTLBuffer new];
        b->_b.buf = (VkBuffer)(uintptr_t)0x502;
        b->_b.mem = (VkDeviceMemory)(uintptr_t)0x602;
        b->_b.map = direct_bytes;
        b->_b.size = sizeof direct_bytes;
        b->_b.imported = 1;
        b->_aliased = YES;
        b->_hostDealloc = ^(void *ptr, NSUInteger len) {
            CHECK(atomic_load(&g_stall_finished) == 1);
            CHECK(saw_freed_mem((VkDeviceMemory)(uintptr_t)0x601));
            CHECK(saw_freed_mem((VkDeviceMemory)(uintptr_t)0x602));
            CHECK(ptr == direct_bytes && len == sizeof direct_bytes);
            ++calls;
        };
    }
    CHECK(pthread_join(exp_th, NULL) == 0);
    g_stall_mem = VK_NULL_HANDLE;
    CHECK(calls == 3);

    surface_views();
    concurrent_accounting();
    // Discrete VRAM budget snapshot + delta coherency across concurrent refresh.
    {
        g_integrated = false;
        g_memp.memoryHeapCount = 1;
        g_memp.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
        g_memp.memoryHeaps[0].size = 1024ull << 20;
        g_budget_ext = 0;
        atomic_store(&g_vram_bytes, 600ull << 20);
        atomic_store(&g_budget_stale, 1);
        atomic_store(&g_budget_delta, 0);
        uint64_t bud = 0, used = 0, delta = 0;
        CHECK(nvmtl_vk_vram_budget(&bud, &used, &delta) == 0);
        CHECK(used == (600ull << 20) && delta == 0);
        atomic_store(&g_budget_delta, 100ull << 20);
        CHECK(nvmtl_vk_vram_budget(&bud, &used, &delta) == 0);
        CHECK(used == (600ull << 20) && delta == (100ull << 20));
        // Next refresh observes 700 MiB (including the 100 MiB delta); concurrent callers must see either
        // (600 MiB, 100 MiB) or (700 MiB, 0), never (600 MiB, 0) across a refresh boundary.
        atomic_store(&g_vram_bytes, 700ull << 20);
        dispatch_group_t bg = dispatch_group_create();
        for (int t = 0; t < 4; ++t) {
            dispatch_group_async(bg, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                for (int k = 0; k < 200; ++k) {
                    if (k & 1) atomic_store(&g_budget_stale, 1);
                    uint64_t b = 0, u = 0, d = 0;
                    (void)nvmtl_vk_vram_budget(&b, &u, &d);
                    CHECK((u == (600ull << 20) && d == (100ull << 20)) || (u == (700ull << 20) && d == 0));
                }
            });
        }
        CHECK(!dispatch_group_wait(bg, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)));
        g_integrated = true;
    }
    puts("placed_no_ccs_test: PASS");
    return 0;
}
