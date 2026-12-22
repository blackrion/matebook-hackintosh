// From plugin/: clang -fobjc-arc -Wall -Wextra -Werror -isystem . -isystem ../../external/Vulkan-Headers/include
//   tests/mipmap_range_test.m -framework Foundation -framework Metal -framework IOSurface -framework IOKit
//   -framework CoreFoundation -o /tmp/mipmap_range_test
#ifdef NDEBUG
#error "mipmap_range_test requires assertions"
#else
#import <NVMTLDevice.m>
#include <assert.h>

enum { Levels = 5, Layers = 12 };
static VkImageLayout layout[Levels][Layers];
static nvk_image *image;
static unsigned layers, first, levels, slice, slices, blits, batches, finishes, global_bars, copies;

static void fake_init(void) { g_state = 1; }
static void properties(VkPhysicalDevice dev, VkFormat fmt, VkFormatProperties *p)
{
    (void)dev;
    // Also claim D32_SFLOAT supports blit+linear so M1 proves non-color aspect is rejected anyway.
    if (fmt == VK_FORMAT_R8G8B8A8_UNORM || fmt == VK_FORMAT_D32_SFLOAT)
        p->optimalTilingFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
}
static PFN_vkVoidFunction lookup(VkInstance inst, const char *name)
{
    (void)inst;
    assert(!strcmp(name, "vkGetPhysicalDeviceFormatProperties"));
    return (PFN_vkVoidFunction)properties;
}

static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                    VkDependencyFlags flags, uint32_t nm, const VkMemoryBarrier *mem,
                    uint32_t nb, const VkBufferMemoryBarrier *buf, uint32_t n, const VkImageMemoryBarrier *b)
{
    (void)cb; (void)flags; (void)nb; (void)buf;
    ++batches;
    if (nm) {
        assert(nm == 1 && mem != NULL);
        assert((mem[0].srcAccessMask & VK_ACCESS_MEMORY_WRITE_BIT) != 0);
        assert((mem[0].dstAccessMask & (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)) != 0);
        ++global_bars;
    }
    bool seen[Levels][Layers] = {0};
    assert(n <= 5);
    if (n && b->newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        if (src == VK_PIPELINE_STAGE_TRANSFER_BIT && (dst & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT))
            ++finishes;
    }
    for (unsigned i = 0; i < n; ++i) {
        VkImageSubresourceRange r = b[i].subresourceRange;
        assert(b[i].image == (VkImage)image->img && r.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
        assert(r.baseMipLevel < Levels && r.levelCount && r.levelCount <= Levels - r.baseMipLevel);
        assert(r.baseArrayLayer < layers && r.layerCount && r.layerCount <= layers - r.baseArrayLayer);
        if (b[i].newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
            assert(n == 1 && r.baseMipLevel == first + blits && r.levelCount == 1);
            assert(r.baseArrayLayer == slice && r.layerCount == slices);
            assert(b[i].srcAccessMask == VK_ACCESS_TRANSFER_WRITE_BIT && b[i].dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT);
        } else if (b[i].newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && src == VK_PIPELINE_STAGE_TRANSFER_BIT && (dst & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)) {
            VkAccessFlags wantSrc = b[i].oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
            assert(b[i].srcAccessMask == wantSrc && b[i].dstAccessMask == VK_ACCESS_SHADER_READ_BIT);
        }
        for (unsigned l = r.baseMipLevel; l < r.baseMipLevel + r.levelCount; ++l)
            for (unsigned z = r.baseArrayLayer; z < r.baseArrayLayer + r.layerCount; ++z) {
                assert(!seen[l][z] && layout[l][z] == b[i].oldLayout);
                seen[l][z] = true;
                layout[l][z] = b[i].newLayout;
            }
    }
}

static int32_t dim(unsigned size, unsigned l) { return (size >> l) ?: 1; }
static void check_region(VkImageSubresourceLayers r, const VkOffset3D *o, unsigned l, VkImageLayout expected)
{
    assert(r.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && r.mipLevel == l);
    assert(r.baseArrayLayer == slice && r.layerCount == slices);
    assert(!o[0].x && !o[0].y && !o[0].z);
    assert(o[1].x == dim(image->w, l) && o[1].y == dim(image->h, l));
    assert(o[1].z == (image->mtl_type == 7 ? dim(image->layers, l) : 1));
    for (unsigned z = slice; z < slice + slices; ++z) assert(layout[l][z] == expected);
}
static void blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl,
                 uint32_t n, const VkImageBlit *b, VkFilter filter)
{
    (void)cb;
    assert(s == (VkImage)image->img && d == s && n == 1 && filter == VK_FILTER_LINEAR);
    assert(sl == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && dl == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    assert(blits + 1 < levels);
    check_region(b->srcSubresource, b->srcOffsets, first + blits, sl);
    check_region(b->dstSubresource, b->dstOffsets, first + blits + 1, dl);
    ++blits;
}
static void copy_buf_to_img(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout lay,
                            uint32_t n, const VkBufferImageCopy *r)
{
    (void)cb; (void)src; (void)r;
    assert(dst == (VkImage)image->img && lay == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && n == 1);
    ++copies;
}

enum Path { Root, View, NestedView, Pool, FullAPI };
static void run(unsigned type, unsigned depth, enum Path path, unsigned l0, unsigned nl, unsigned z0, unsigned nz)
{
    NVMTLTexture *root = [NVMTLTexture new];
    root->_fmt = MTLPixelFormatRGBA8Unorm;
    image = &root->_i;
    layers = type == 7 ? 1 : (depth ?: 1);
    first = l0; levels = nl; slice = z0; slices = nz;
    blits = batches = finishes = global_bars = copies = 0;
    VkImageLayout initial = path == Pool ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    *image = (nvk_image){ .img = (void *)1, .mtl_type = type, .layers = depth, .mips = Levels,
        .fmt = VK_FORMAT_R8G8B8A8_UNORM, .layout = initial, .w = 157, .h = type == 1 ? 1 : type == 5 || type == 6 ? 157 : 51 };
    for (unsigned l = 0; l < Levels; ++l)
        for (unsigned z = 0; z < layers; ++z) layout[l][z] = initial;
    NVMTLBlitCommandEncoder *enc = [NVMTLBlitCommandEncoder new];
    enc->_cb = [NVMTLCommandBuffer new];
    enc->_cb->_c.cb = (void *)2;
    if (path == FullAPI) {
        assert(!nvmtl_vk_cmd_image_gen_mipmaps(&enc->_cb->_c, image));
    } else {
        NVMTLTexture *t = root;
        if (path == View || path == Pool) {
            t = [NVMTLTexture new];
            t->_parent = root;
            t->_fmt = root->_fmt;
            t->_baseLevel = l0; t->_mips = nl;
            t->_baseSlice = z0; t->_viewSlices = path == Pool ? 0 : nz;
        } else if (path == NestedView) {
            // Simulate nested view: outer view at level 1..4 slice 1..3, inner view relative +1 level, +1 slice
            NVMTLTexture *v1 = [NVMTLTexture new];
            v1->_parent = root; v1->_fmt = root->_fmt;
            v1->_baseLevel = 1; v1->_mips = 4; v1->_baseSlice = 1; v1->_viewSlices = 3;
            t = [NVMTLTexture new];
            t->_parent = v1->_parent ? v1->_parent : v1;
            t->_fmt = v1->_fmt;
            t->_baseLevel = v1->_baseLevel + (l0 - 1); t->_mips = nl;
            t->_baseSlice = v1->_baseSlice + (z0 - 1); t->_viewSlices = nz;
        }
        [enc generateMipmapsForTexture:t];
        assert(root->_mipsWritten == (nl > 1));
    }
    assert(blits == nl - 1 && finishes == (nl > 1));
    if (nl == 1) {
        assert(!batches && !global_bars);
    } else {
        assert(global_bars >= 2); // pre-barrier + post-barrier
    }
    assert(image->layout == (nl == 1 ? initial : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    for (unsigned l = 0; l < Levels; ++l)
        for (unsigned z = 0; z < layers; ++z) assert(layout[l][z] == image->layout);
    image->img = NULL;
    enc->_cb->_c.cb = NULL;
}

static void test_single_slice_buffer_upload_autofill(void)
{
    // H1 regression: copyFromBuffer:toTexture: uploading slice 2 of a 4-layer 2DArray must ONLY generate mips for slice 2.
    NVMTLTexture *root = [NVMTLTexture new];
    root->_fmt = MTLPixelFormatRGBA8Unorm;
    image = &root->_i;
    layers = 4; first = 0; levels = 3; slice = 2; slices = 1;
    blits = batches = finishes = global_bars = copies = 0;
    *image = (nvk_image){ .img = (void *)1, .mtl_type = 3, .layers = 4, .mips = 3, .bpp = 4, .bw = 1, .bh = 1,
        .fmt = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_UNDEFINED, .w = 16, .h = 16 };
    for (unsigned l = 0; l < 3; ++l)
        for (unsigned z = 0; z < 4; ++z) layout[l][z] = VK_IMAGE_LAYOUT_UNDEFINED;

    NVMTLBuffer *buf = [NVMTLBuffer new];
    buf->_b.buf = (void *)3;
    buf->_b.size = 16 * 16 * 4;
    NVMTLBlitCommandEncoder *enc = [NVMTLBlitCommandEncoder new];
    enc->_cb = [NVMTLCommandBuffer new];
    enc->_cb->_c.cb = (void *)2;

    [enc copyFromBuffer:buf sourceOffset:0 sourceBytesPerRow:16 * 4 sourceBytesPerImage:16 * 16 * 4
             sourceSize:MTLSizeMake(16, 16, 1) toTexture:root destinationSlice:2 destinationLevel:0
      destinationOrigin:MTLOriginMake(0, 0, 0)];

    assert(copies == 1);
    assert(blits == 2); // mip 0->1 and 1->2 ONLY on slice 2 (checked by check_region!)
    assert(finishes == 1);
    assert(image->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    for (unsigned l = 0; l < 3; ++l)
        for (unsigned z = 0; z < 4; ++z) assert(layout[l][z] == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    buf->_b.buf = NULL;
    image->img = NULL;
    enc->_cb->_c.cb = NULL;
}

static void test_rejected_views_and_depth(void)
{
    NVMTLTexture *root = [NVMTLTexture new];
    root->_fmt = MTLPixelFormatRGBA8Unorm;
    image = &root->_i;
    *image = (nvk_image){ .img = (void *)1, .mtl_type = 2, .layers = 1, .mips = 4,
        .fmt = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_GENERAL, .w = 32, .h = 32 };
    NVMTLBlitCommandEncoder *enc = [NVMTLBlitCommandEncoder new];
    enc->_cb = [NVMTLCommandBuffer new];
    enc->_cb->_c.cb = (void *)2;

    // M2: reinterpreted view (UNORM -> sRGB) must be refused cleanly without mutating layout or _mipsWritten
    NVMTLTexture *srgbView = [NVMTLTexture new];
    srgbView->_parent = root;
    srgbView->_fmt = MTLPixelFormatRGBA8Unorm_sRGB;
    srgbView->_baseLevel = 0; srgbView->_mips = 4; srgbView->_baseSlice = 0; srgbView->_viewSlices = 1;
    batches = blits = finishes = global_bars = 0;
    [enc generateMipmapsForTexture:srgbView];
    assert(!batches && !blits && !root->_mipsWritten && image->layout == VK_IMAGE_LAYOUT_GENERAL);

    // M1: depth format (even when device reports blit feature bits!) must be refused before any barrier/blit
    NVMTLTexture *depthTex = [NVMTLTexture new];
    depthTex->_fmt = MTLPixelFormatDepth32Float;
    image = &depthTex->_i;
    *image = (nvk_image){ .img = (void *)1, .mtl_type = 2, .layers = 1, .mips = 4,
        .fmt = VK_FORMAT_D32_SFLOAT, .layout = VK_IMAGE_LAYOUT_GENERAL, .w = 32, .h = 32 };
    batches = blits = finishes = global_bars = 0;
    [enc generateMipmapsForTexture:depthTex];
    assert(!batches && !blits && !depthTex->_mipsWritten && image->layout == VK_IMAGE_LAYOUT_GENERAL);
    assert(nvmtl_vk_cmd_image_gen_mipmaps(&enc->_cb->_c, image) == -1);
    assert(!batches && !blits);

    root->_i.img = NULL;
    depthTex->_i.img = NULL;
    enc->_cb->_c.cb = NULL;
}

static void invalid_ranges(void)
{
    nvk_cmdbuf c = {0};
    nvk_image im = { .img = (void *)1, .fmt = VK_FORMAT_R8G8B8A8_UNORM, .mips = 5, .layers = 3, .layout = VK_IMAGE_LAYOUT_GENERAL };
    batches = blits = 0;
    assert(nvmtl_vk_cmd_image_gen_mipmaps(NULL, &im) == -1);
    assert(nvmtl_vk_cmd_image_gen_mipmaps(&c, NULL) == -1);
    assert(nvmtl_vk_cmd_image_gen_mipmaps(&c, &im) == -1);
    c.cb = (void *)2;
    im.img = NULL;
    assert(nvmtl_vk_cmd_image_gen_mipmaps(&c, &im) == -1);
    im.img = (void *)1;
    c.in_rp = 1;
    assert(nvmtl_vk_cmd_image_gen_mipmaps(&c, &im) == -1);
    c.in_rp = 0;
    im.fmt = VK_FORMAT_UNDEFINED;
    assert(nvmtl_vk_cmd_image_gen_mipmaps(&c, &im) == -1);
    im.fmt = VK_FORMAT_R8G8B8A8_UNORM;
    assert(!nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 0, 2, 0, 0));
    assert(!nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 0, 0, 0, 1));
    assert(nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 5, 0, 0, 1) == -1);
    assert(nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 0, 1, 3, 0) == -1);
    assert(nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 1, UINT32_MAX, 0, 1) == -1);
    assert(nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 0, 2, 1, UINT32_MAX) == -1);
    im.mtl_type = 7;
    assert(nvmtl_vk_cmd_image_gen_mipmaps_range(&c, &im, 0, 2, 0, 2) == -1);
    im.mips = 0;
    assert(!nvmtl_vk_cmd_image_gen_mipmaps(&c, &im));
    assert(!batches && !blits && im.layout == VK_IMAGE_LAYOUT_GENERAL);
}

int main(void)
{
    @autoreleasepool {
        pthread_once(&g_vk_once, fake_init);
        pvkGetInstanceProcAddr = lookup;
        pvkCmdPipelineBarrier = barrier;
        pvkCmdBlitImage = blit;
        pvkCmdCopyBufferToImage = copy_buf_to_img;
        invalid_ranges();
        test_rejected_views_and_depth();
        test_single_slice_buffer_upload_autofill();
        // metal_blit_readback runMip modes 0 through 4
        run(2, 1, Root, 0, 5, 0, 1);
        run(3, 3, Root, 0, 5, 0, 3);
        run(3, 3, View, 0, 3, 1, 1);
        run(2, 1, View, 1, 3, 0, 1);
        run(3, 3, View, 1, 3, 1, 2);
        run(3, 4, View, 1, 3, 1, 2); // all five final barriers
        run(3, 4, NestedView, 2, 3, 2, 2); // nested view accumulation
        run(3, 4, View, 2, 1, 1, 2); // single-level no-op
        run(2, 1, Pool, 0, 1, 0, 1); // realistic Wave B1 single-level 2D pool wrapper (no-op)
        run(3, 4, Pool, 0, 5, 0, 4); // multi-mip non-view wrapper with _viewSlices==0
        run(1, 4, FullAPI, 0, 5, 0, 4);
        run(5, 6, Root, 0, 5, 0, 6);
        run(6, 12, FullAPI, 0, 5, 0, 12);
        run(7, 13, FullAPI, 0, 5, 0, 1);
        run(7, 13, View, 1, 4, 0, 1);
        run(2, 0, FullAPI, 0, 5, 0, 1);
    }
    puts("mipmap_range_test passed");
    return 0;
}
#endif
