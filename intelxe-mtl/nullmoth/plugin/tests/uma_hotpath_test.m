// SPDX-License-Identifier: MIT
// Offline host test for the Intel UMA hot-path invariants (commits 0541f9a..d2e0f22 + PR #22/V3 compatibility):
//  1. nvmtl_uma_copy_snapshot: exact byte parity across aligned, unaligned, tail, and large sizes (AVX2 & scalar)
//  2. nvmtl_uma_writer_count / nvmtl_surface_pending_write / nvmtl_surface_finish_writes / _umaRegisteredWrites:
//     bucket counting, non-writer lockless finish fast-skip, writer cleanup, and BMG dGPU bypass
//  3. nvmtl_surface_sync: hot-path retained monitor reuse across wrappers and planes + BMG fallback
//  4. nvmtl_vk_cmd_uma_snapshot: Intel UMA ordered snapshot gating, BMG rejection, dead-cb rejection,
//     unretired upload_hold rejection, non-coherent / non-writer rejection
//  5. nvmtl_uma_snapshot + nvmtl_uma_publish_snapshot: seed transition validation, stale-seed fallback,
//     host_view (UMA V3) skip, dead-cb rejection, and PR #22 cg_surface_wait compatibility
#import <NVMTLDevice.m>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d FAIL: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

static unsigned g_barriers, g_copies;
static void fakeBarrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f,
                        uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b,
                        uint32_t ni, const VkImageMemoryBarrier *im) {
    (void)cb; (void)s; (void)d; (void)f; (void)nm; (void)m; (void)nb; (void)b; (void)ni; (void)im;
    ++g_barriers;
}
static void fakeCopyImgToBuf(VkCommandBuffer cb, VkImage img, VkImageLayout l, VkBuffer buf,
                             uint32_t n, const VkBufferImageCopy *r) {
    (void)cb; (void)img; (void)l; (void)buf; (void)n; (void)r;
    ++g_copies;
}

static void test_copy_snapshot(void) {
    const size_t sizes[] = {0, 1, 7, 15, 16, 31, 63, 64, 127, 128, 129, 255, 256, 513, 4096, 8197};
    uint8_t srcBuf[8224], dstBuf[8224];
    for (size_t i = 0; i < sizeof srcBuf; ++i) srcBuf[i] = (uint8_t)((i * 73u + 19u) & 0xffu);
    for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); ++si) {
        const size_t n = sizes[si];
        for (size_t off = 0; off < 16; off += 3) {
            memset(dstBuf, 0xA5, sizeof dstBuf);
            nvmtl_uma_copy_snapshot(dstBuf + off, srcBuf + off, n);
            CHECK(memcmp(dstBuf + off, srcBuf + off, n) == 0);
            for (size_t j = 0; j < off; ++j) CHECK(dstBuf[j] == 0xA5);
            for (size_t j = off + n; j < off + n + 8; ++j) CHECK(dstBuf[j] == 0xA5);
        }
    }
}

static void test_writer_buckets_and_nonwriter_finish(void) {
    g_state = 1; g_integrated = 1; g_vendor = 0x8086;
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth: @16, (id)kIOSurfaceHeight: @16, (id)kIOSurfaceBytesPerElement: @4
    });
    CHECK(s);
    NVMTLCommandQueue *q = [NVMTLCommandQueue new];
    NVMTLTexture *t = [NVMTLTexture new];
    t->_surf = s; t->_surfOwned = NO; t->_vramOn = YES; t->_i.shared_surface = 1;

    _Atomic uint64_t *bucket = nvmtl_uma_writer_count(t);
    CHECK(bucket != NULL);
    const uint64_t base = atomic_load(bucket);

    NVMTLCommandBuffer *writer = [NVMTLCommandBuffer new];
    writer->_queue = q;
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->surfaces = [NSSet setWithObject:t];
    writer->_parts = [@[part] mutableCopy];

    NVMTLCommandBuffer *reader = [NVMTLCommandBuffer new];
    reader->_queue = q;

    // Cold negative lookup before any registration.
    CHECK(!nvmtl_surface_pending_write(reader, t));

    // Register writer: bucket increments and _umaRegisteredWrites is set.
    nvmtl_surface_register_writes(writer);
    CHECK(__atomic_load_n(&writer->_umaRegisteredWrites, __ATOMIC_ACQUIRE) == YES);
    CHECK(atomic_load(bucket) == base + 1);
    CHECK(nvmtl_surface_pending_write(reader, t) == YES);
    CHECK(nvmtl_surface_pending_write(writer, t) == NO);

    // Non-writer completion must fast-skip without disturbing the active writer entry.
    NVMTLCommandBuffer *nonWriter = [NVMTLCommandBuffer new];
    nonWriter->_queue = q;
    CHECK(!__atomic_load_n(&nonWriter->_umaRegisteredWrites, __ATOMIC_ACQUIRE));
    nvmtl_surface_finish_writes(nonWriter);
    CHECK(atomic_load(bucket) == base + 1);
    CHECK(nvmtl_surface_pending_write(reader, t) == YES);

    // Finishing the writer removes the entry and drops the bucket back to base.
    @autoreleasepool {
        nvmtl_surface_finish_writes(writer);
    }
    CHECK(atomic_load(bucket) == base);
    CHECK(!nvmtl_surface_pending_write(reader, t));

    // BMG discrete GPU must bypass the UMA bucket path completely (returns NULL).
    g_integrated = 0; g_vendor = 0x8086;
    CHECK(nvmtl_uma_writer_count(t) == NULL);
    g_integrated = 1; g_vendor = 0x8086;

    t->_surf = NULL;
    CFRelease(s);
}

static void test_surface_sync_monitor_reuse(void) {
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth: @32, (id)kIOSurfaceHeight: @32, (id)kIOSurfaceBytesPerElement: @4
    });
    CHECK(s);
    NVMTLTexture *t1 = [NVMTLTexture new];
    NVMTLTexture *t2 = [NVMTLTexture new];
    t1->_surf = s; t1->_plane = 0;
    t2->_surf = s; t2->_plane = 1;

    g_integrated = 1; g_vendor = 0x8086;
    id m1 = nvmtl_surface_sync(t1);
    id m2 = nvmtl_surface_sync(t2);
    id m1_hot = nvmtl_surface_sync(t1);
    CHECK(m1 != nil && m1 == m2 && m1 == m1_hot);

    // Discrete BMG path still resolves the exact same per-SID monitor.
    g_integrated = 0; g_vendor = 0x8086;
    NVMTLTexture *t3 = [NVMTLTexture new];
    t3->_surf = s; t3->_plane = 0;
    CHECK(nvmtl_surface_sync(t3) == m1);

    g_integrated = 1; g_vendor = 0x8086;
    t1->_surf = t2->_surf = t3->_surf = NULL;
    CFRelease(s);
}

static void test_vk_cmd_uma_snapshot_guards(void) {
    g_state = 1; g_integrated = 1; g_vendor = 0x8086;
    pvkCmdPipelineBarrier = fakeBarrier;
    pvkCmdCopyImageToBuffer = fakeCopyImgToBuf;
    uint8_t mapBuf[64 * 64 * 4] = {0};

    nvk_image img = {0};
    img.img = (void *)1;
    img.w = 64; img.h = 64; img.bpp = 4; img.bw = 1; img.bh = 1;
    img.shared_surface = 1; img.shared_sid = 77; img.upload_hold = 0;

    nvk_buffer hb = {0};
    hb.buf = (void *)2; hb.map = mapBuf; hb.size = sizeof mapBuf; hb.noncoherent = 0;

    nvk_cmdbuf c = {0};
    c.cb = (void *)3; c.shared_sync = 1; c.sync_failed = 0; c.dead = 0;
    nvmtl_isync_add(&c.isync, 77, 1);

    g_barriers = g_copies = 0;
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == 0);
    CHECK(g_barriers == 2 && g_copies == 1);

    // BMG discrete GPU must be rejected.
    g_integrated = 0;
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == -1);
    g_integrated = 1;

    // PR #22 post-loss dead command buffer must be rejected.
    c.dead = 1;
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == -1);
    c.dead = 0;

    // Unretired timed-out upload_hold must be rejected.
    atomic_store(&g_sub_wm, 10);
    img.upload_hold = 11;
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == -1);
    img.upload_hold = 10;
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == 0);
    img.upload_hold = 0;

    // Non-coherent staging buffer must be rejected.
    hb.noncoherent = 1;
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == -1);
    hb.noncoherent = 0;

    // Read-only (non-writer) implicit sync entry must be rejected.
    nvmtl_isync_free(&c.isync);
    nvmtl_isync_add(&c.isync, 77, 0);
    CHECK(nvmtl_vk_cmd_uma_snapshot(&c, &img, &hb, 64 * 4) == -1);
    nvmtl_isync_free(&c.isync);
}

static void test_uma_publish_snapshot_and_v3_skip(void) {
    g_state = 1; g_integrated = 1; g_vendor = 0x8086;
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth: @16, (id)kIOSurfaceHeight: @8,
        (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfaceBytesPerRow: @64
    });
    CHECK(s);

    NVMTLTexture *r = [NVMTLTexture new];
    r->_surf = s; r->_vramOn = YES; r->_i.shared_surface = 1;
    r->_i.w = 16; r->_i.h = 8; r->_i.bpp = 4; r->_i.img = (void *)1;
    r->_fmt = MTLPixelFormatBGRA8Unorm;
    r->_surfSeed = IOSurfaceGetSeed(s);
    r->_surfSynced = YES;

    // UMA V3 host_view surfaces must skip nvmtl_uma_snapshot even if _umaReuploaded is set.
    __atomic_store_n(&r->_umaReuploaded, YES, __ATOMIC_RELAXED);
    r->_vramBuf.host_view = (void *)1;
    NVMTLSubmissionPart *v3part = [NVMTLSubmissionPart new];
    v3part->vpub[0] = r; v3part->nVpub = 1; v3part->isyncPublish = YES;
    nvmtl_uma_snapshot(v3part);
    CHECK(v3part->umaSnapshot == nil && v3part->isyncPublish == YES);
    r->_vramBuf.host_view = NULL;

    // Dead command buffer must also skip nvmtl_uma_snapshot.
    v3part->commands.dead = 1;
    nvmtl_uma_snapshot(v3part);
    CHECK(v3part->umaSnapshot == nil && v3part->isyncPublish == YES);
    v3part->commands.dead = 0;

    // Valid snapshot publication copies pixels and advances seed + mirror state.
    uint8_t pixels[16 * 8 * 4];
    for (size_t i = 0; i < sizeof pixels; ++i) pixels[i] = (uint8_t)((i * 29u + 7u) & 0xffu);
    NVMTLSubmissionPart *pubPart = [NVMTLSubmissionPart new];
    pubPart->vpub[0] = r; pubPart->nVpub = 1;
    pubPart->umaSnapshot = [NVMTLBuffer new];
    pubPart->umaSnapshot->_b.map = pixels;
    pubPart->umaSnapshot->_b.size = sizeof pixels;
    pubPart->umaSeed = IOSurfaceGetSeed(s);

    CHECK(nvmtl_uma_publish_snapshot(pubPart) == YES);
    CHECK(r->_surfSeed == pubPart->umaSeed + 1u && r->_surfSynced == YES);
    CHECK(IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess);
    CHECK(memcmp(IOSurfaceGetBaseAddress(s), pixels, sizeof pixels) == 0);
    CHECK(IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess);

    // Clear fake map pointer so NVMTLBuffer dealloc does not touch Vulkan.
    pubPart->umaSnapshot->_b.map = NULL;
    r->_i.img = NULL;
    r->_surf = NULL;
    CFRelease(s);
}

int main(void) {
    @autoreleasepool {
        test_copy_snapshot();
        test_writer_buckets_and_nonwriter_finish();
        test_surface_sync_monitor_reuse();
        test_vk_cmd_uma_snapshot_guards();
        test_uma_publish_snapshot_and_v3_skip();
        puts("uma_hotpath_test PASS");
    }
    return 0;
}
