// Build like mipmap_range_test.m, also with -fsanitize=thread.
#ifdef NDEBUG
#error "pipeline_cache_test requires assertions"
#endif
#include <stdlib.h>
static unsigned largeAllocations;
static void *checked_malloc(size_t n)
{
    if (n > (32u << 20)) largeAllocations++;
    return malloc(n);
}
#define malloc checked_malloc
#include "../nvmtl_cache_file.h"
#undef malloc
#include <stdarg.h>
// Exercise the real dispatch_once binding under a simulated sandbox denial.
#define NVMTL_VKPCACHE_DIR "/nvpc-denied"
static int deniedDefault;
static int test_openat(int fd, const char *leaf, int flags, ...) {
    if (!strcmp(leaf, "nvpc-denied") && (flags & O_DIRECTORY)) {
        deniedDefault++;
        errno = EPERM;
        return -1;
    }
    if (!(flags & O_CREAT)) return openat(fd, leaf, flags);
    va_list args;
    va_start(args, flags);
    int mode = va_arg(args, int);
    va_end(args);
    return openat(fd, leaf, flags, mode);
}
#define openat test_openat
#import <NVMTLDevice.m>
#undef openat
#include <assert.h>

static struct { nvpc_header header; uint32_t words[9]; } fileImage;
static unsigned creates, merges, destroys, retries, calls, initial;
static int oversize, inject;
static unsigned history[64];
static dispatch_semaphore_t entered, resumeMerge;
static VkPipelineCache expectedData;
static VkPipelineCreationFeedbackFlags feedbackFlags;
static unsigned feedbackRequests;
static VkBaseInStructure existingNext;

static void mock_feedback(const void *next)
{
    if (!next || next == &existingNext) return;
    const VkPipelineCreationFeedbackCreateInfo *request = next;
    assert(request->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO);
    assert(!request->pNext && !request->pipelineStageCreationFeedbackCount && !request->pPipelineStageCreationFeedbacks);
    assert(request->pPipelineCreationFeedback && !request->pPipelineCreationFeedback->flags);
    request->pPipelineCreationFeedback->flags = feedbackFlags;
    feedbackRequests++;
}

static VkResult mock_compute(VkDevice dev, VkPipelineCache cache, uint32_t count,
                             const VkComputePipelineCreateInfo *info,
                             const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    assert(dev == g_dev && cache == pc.handle && count == 1 && info && !allocator && out);
    mock_feedback(info->pNext);
    *out = (VkPipeline)(uintptr_t)1;
    return VK_SUCCESS;
}
static VkResult mock_graphics(VkDevice dev, VkPipelineCache cache, uint32_t count,
                              const VkGraphicsPipelineCreateInfo *info,
                              const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    assert(dev == g_dev && cache == pc.handle && count == 1 && info && !allocator && out);
    mock_feedback(info->pNext);
    *out = (VkPipeline)(uintptr_t)2;
    return VK_SUCCESS;
}

static void check_seed_feedback(void)
{
    VkComputePipelineCreateInfo compute = {0};
    VkGraphicsPipelineCreateInfo graphics = {0};
    VkPipeline pipeline;
    void *opaque = NULL;
    pvkCreateGraphicsPipelines = mock_graphics;
    uint64_t dirty = atomic_load(&pc.dirty);
    assert(!pc.training && pc.queue && pc.seedFeedback && !atomic_load(&pc.scheduled));
    feedbackFlags = VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT |
                    VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT;
    assert(nvmtl_pc_compute(&compute, &pipeline) == VK_SUCCESS && pipeline && !compute.pNext);
    assert(nvmtl_opaque_CreateComputePipelines(g_dev, pc.handle, 1, &compute, NULL, &opaque) == VK_SUCCESS);
    assert(opaque && !compute.pNext);
    assert(nvmtl_opaque_CreateGraphicsPipelines(g_dev, pc.handle, 1, &graphics, NULL, &opaque) == VK_SUCCESS);
    assert(opaque && !graphics.pNext && feedbackRequests == 3);
    assert(atomic_load(&pc.dirty) == dirty && !atomic_load(&pc.scheduled));
    VkPipelineCreationFeedback outcome = {0};
    VkPipelineCreationFeedbackCreateInfo request;
    pc.training = 1;
    assert(!nvmtl_pc_request_feedback(pc.handle, NULL, &request, &outcome));
    pc.training = 0;

    // Simulate a writer already queued so the test can inspect the dirty
    // generation without starting a timer on these short-lived mock handles.
    atomic_store(&pc.scheduled, 1);
    feedbackFlags = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT;
    assert(nvmtl_pc_compute(&compute, &pipeline) == VK_SUCCESS && atomic_load(&pc.dirty) == dirty + 1);
    feedbackFlags = VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT;
    assert(nvmtl_pc_compute(&compute, &pipeline) == VK_SUCCESS && atomic_load(&pc.dirty) == dirty + 2);
    feedbackFlags = 0;
    assert(nvmtl_pc_compute(&compute, &pipeline) == VK_SUCCESS && atomic_load(&pc.dirty) == dirty + 3);
    compute.pNext = &existingNext;
    assert(nvmtl_pc_compute(&compute, &pipeline) == VK_SUCCESS && atomic_load(&pc.dirty) == dirty + 4);
    assert(compute.pNext == &existingNext && feedbackRequests == 6);
    nvmtl_pc_note_result(VK_ERROR_DEVICE_LOST, &(VkPipelineCreationFeedback){0});
    assert(atomic_load(&pc.dirty) == dirty + 4);
    atomic_store(&pc.scheduled, 0);
}
static VkResult mock_create(VkDevice dev, const VkPipelineCacheCreateInfo *info,
                            const VkAllocationCallbacks *a, VkPipelineCache *out)
{
    assert(dev == g_dev && !a && !info->flags);
    initial = info->initialDataSize ? ((const uint32_t *)info->pInitialData)[8] : 0;
    assert(creates < 64);
    history[creates] = initial;
    *out = (VkPipelineCache)(uintptr_t)++creates;
    return VK_SUCCESS;
}
static VkResult mock_merge(VkDevice dev, VkPipelineCache dst, uint32_t count, const VkPipelineCache *src)
{
    assert(dev == g_dev && count == 1 && dst && *src && dst != *src);
    if (g_state == 1 && atomic_load(&pc.loadState) == 0) {
        assert(dst != pc.handle && *src == pc.handle);
        expectedData = dst;
        if (entered) {
            dispatch_semaphore_signal(entered);
            assert(!dispatch_semaphore_wait(resumeMerge, dispatch_time(DISPATCH_TIME_NOW, 5*NSEC_PER_SEC)));
        }
    }
    merges++;
    return VK_SUCCESS;
}
static void mock_destroy(VkDevice dev, VkPipelineCache h, const VkAllocationCallbacks *a)
{
    assert(dev == g_dev && h && !a);
    if (expectedData == h) expectedData = VK_NULL_HANDLE;
    destroys++;
}
static VkResult mock_data(VkDevice dev, VkPipelineCache h, size_t *n, void *p)
{
    assert(dev == g_dev && h == (expectedData ?: pc.handle));
    if (!p) { *n = oversize ? NVPC_LIMIT : sizeof fileImage.words; return VK_SUCCESS; }
    calls++;
    if (retries) { retries--; return VK_INCOMPLETE; }
    if (inject) { inject = 0; nvmtl_pc_note_created(); }
    memcpy(p, fileImage.words, *n);
    return VK_SUCCESS;
}
static PFN_vkVoidFunction mock_proc(VkDevice dev, const char *name)
{
    assert(dev == g_dev);
    if (!strcmp(name, "vkCreatePipelineCache")) return (PFN_vkVoidFunction)mock_create;
    if (!strcmp(name, "vkGetPipelineCacheData")) return (PFN_vkVoidFunction)mock_data;
    if (!strcmp(name, "vkMergePipelineCaches")) return (PFN_vkVoidFunction)mock_merge;
    if (!strcmp(name, "vkDestroyPipelineCache")) return (PFN_vkVoidFunction)mock_destroy;
    return NULL;
}

static void put(int fd, const char *name, unsigned marker)
{
    fileImage.words[8] = marker;
    assert(nvpc_pack(&fileImage.header, &pc.key, sizeof fileImage.words));
    assert(!nvmtl_cf_write_at(fd, name, &fileImage, sizeof(nvpc_header) + sizeof fileImage.words));
}

static void format_tests(int fd)
{
    const char *name = "test";
    put(fd, name, 1);
    nvpc_header *h = nvpc_read(fd, name, &pc.key, 0, 0);
    assert(h && h->bytes == 36);
    free(h);
    for (size_t i = 0; i < sizeof(nvpc_header); i++) {
        uint8_t *b = (void *)&fileImage;
        b[i] ^= 1;
        assert(!nvmtl_cf_write_at(fd, name, b, sizeof(nvpc_header)+36));
        assert(!nvpc_read(fd, name, &pc.key, 0, 0));
        b[i] ^= 1;
    }
    for (unsigned i = 0; i < 8; i++) {
        fileImage.words[i] ^= 0x80;
        assert(!nvpc_inner(&pc.key, fileImage.words, 36));
        fileImage.words[i] ^= 0x80;
    }
    assert(!nvpc_inner(&pc.key, fileImage.words, 31));
    uint32_t bad[] = {31, 33, 36, UINT32_MAX};
    for (unsigned i = 0; i < 4; ++i) {
        fileImage.words[0] = bad[i];
        assert(!nvpc_inner(&pc.key, fileImage.words, 36));
    }
    fileImage.words[0] = 32;
    put(fd, name, 1);
    int f = openat(fd, name, O_RDWR);
    assert(f >= 0 && pwrite(f, "X", 1, 0) == 1);
    assert(!nvpc_read(fd, name, &pc.key, 0, 0));
    assert(!ftruncate(f, 5) && !nvpc_read(fd, name, &pc.key, 0, 0));
    assert(!ftruncate(f, NVPC_LIMIT+1) && !nvpc_read(fd, name, &pc.key, 0, 0));
    assert(!largeAllocations);
    close(f);
    put(fd, name, 1);
    assert(!symlinkat(name, fd, "link") && !nvpc_read(fd, "link", &pc.key, 0, 1));
}

int main(void)
{
    @autoreleasepool {
        char tmp[PATH_MAX];
        assert(snprintf(tmp, sizeof tmp, "%s/nvpc.XXXXXX", getenv("TMPDIR") ?: "/tmp") < (int)sizeof tmp);
        assert(mkdtemp(tmp));
        NSString *base = @(tmp), *seed = [base stringByAppendingPathComponent:@"seed"];
        NSString *local = [base stringByAppendingPathComponent:@"local"];
        assert(!mkdir(seed.fileSystemRepresentation, 0700));
        setenv("NVMTL_VKPCACHE", local.fileSystemRepresentation, 1);
        int fd = nvmtl_pc_local_fd(), sd = open(seed.fileSystemRepresentation, O_RDONLY|O_DIRECTORY);
        assert(fd >= 0 && sd >= 0);
        NSString *collision = [local stringByAppendingPathComponent:
            [NSString stringWithFormat:@".probe-%d-1.spv", getpid()]];
        NSData *keep = [@"existing probe" dataUsingEncoding:NSUTF8StringEncoding];
        assert([keep writeToFile:collision atomically:NO] && !nvmtl_dir_writable(local));
        assert([keep isEqualToData:[NSData dataWithContentsOfFile:collision]]);
        uint8_t a[32], b[32];
        uint32_t modes[4] = {0};
        setenv("anv_xe2_force_simd32_cs", "0", 1);
        nvpc_digest(a, modes);
        setenv("anv_xe2_force_simd32_cs", "1", 1);
        nvpc_digest(b, modes);
        assert(memcmp(a, b, sizeof a));
        setenv("NVMTL_NO_VKPCACHE", "1", 1);
        nvmtl_pc_init(g_dev, NULL);
        assert(!pc.handle && !pc.create);
        unsetenv("NVMTL_NO_VKPCACHE");
        pvkGetDeviceProcAddr = mock_proc;
        setenv("MESA_SPIRV_READ_PATH", tmp, 1);
        nvmtl_pc_init(g_dev, NULL);
        assert(pc.handle && !pc.queue && !pc.local[0] && !initial);
        unsetenv("MESA_SPIRV_READ_PATH");
        mock_destroy(g_dev, pc.handle, NULL);
        // Sandboxed apps get EACCES/EPERM on /tmp; that must NOT disable vkpcache persistence.
        NSString *deniedTmp = [base stringByAppendingPathComponent:@"denied_tmp"];
        assert(!mkdir(deniedTmp.fileSystemRepresentation, 0000));
        assert(!nvmtl_pc_options_in(deniedTmp.fileSystemRepresentation));
        assert(!chmod(deniedTmp.fileSystemRepresentation, 0700));
        NSString *anvOpt = [deniedTmp stringByAppendingPathComponent:@"anv_opts_test"];
        assert([@"1" writeToFile:anvOpt atomically:NO encoding:NSUTF8StringEncoding error:nil]);
        assert(nvmtl_pc_options_in(deniedTmp.fileSystemRepresentation));
        assert(!unlink(anvOpt.fileSystemRepresentation));
        assert(!nvmtl_pc_options_in(deniedTmp.fileSystemRepresentation));
        pc.handle = VK_NULL_HANDLE;
        destroys = 0;
        pc.key = (nvpc_key){ {'N','V','P','C'}, 1, sizeof(nvpc_header), 0x8086, 123, 456, {1}, {2} };
        snprintf(pc.local, sizeof pc.local, "test-%064x.nvpc", 123);
        assert(nvmtl_pc_entry(pc.local));
        fileImage.words[0] = 32;
        fileImage.words[1] = 1;
        fileImage.words[2] = pc.key.vendor;
        fileImage.words[3] = pc.key.device;
        memcpy(fileImage.words+4, pc.key.uuid, 16);
        format_tests(fd);
        nvmtl_pc_load(sd, fd, "seed", 0);
        assert(!initial && pc.handle);
        put(sd, "seed", 1);
        nvmtl_pc_load(sd, fd, "seed", 0);
        assert(initial == 1 && !merges);
        put(fd, pc.local, 2);
        nvmtl_pc_load(-1, fd, "seed", 0);
        assert(initial == 2 && !merges);
        unsigned start = creates;
        nvmtl_pc_load(sd, fd, "seed", 0);
        assert(creates == start + 2 && history[start] == 2 && history[start+1] == 1);
        assert(initial == 1 && merges == 1 && destroys == 1);
        assert(!nvmtl_cf_write_at(fd, pc.local, "bad", 3));
        nvmtl_pc_load(sd, fd, "seed", 0);
        assert(initial == 1 && faccessat(fd, pc.local, F_OK, 0));
        assert(!nvmtl_cf_write_at(sd, "seed", "bad", 3));
        nvmtl_pc_load(sd, fd, "seed", 0);
        assert(!initial && !faccessat(sd, "seed", F_OK, 0));
        assert(nvmtl_pc_due(0, 14ull*NSEC_PER_SEC) == 15ull*NSEC_PER_SEC);
        assert(nvmtl_pc_due(0, 4ull*NSEC_PER_SEC) == 6ull*NSEC_PER_SEC);
        g_state = 1;
        retries = 3;
        assert(!nvmtl_pc_snapshot(pc.handle) && calls == 3);
        retries = 2;
        nvpc_header *h = nvmtl_pc_snapshot(pc.handle);
        assert(h && calls == 6);
        free(h);
        put(fd, pc.local, 3);
        assert(!flock(fd, LOCK_EX|LOCK_NB));
        nvmtl_pc_save();
        assert(merges == 1 && calls == 6);
        assert(!flock(fd, LOCK_UN));
        NSString *disk = [local stringByAppendingPathComponent:@(pc.local)];
        NSData *before = [NSData dataWithContentsOfFile:disk];
        oversize = 1;
        nvmtl_pc_save();
        assert(merges == 2 && initial == 3 && calls == 6);
        assert(before.length && [before isEqualToData:[NSData dataWithContentsOfFile:disk]]);
        oversize = 0;
        entered = dispatch_semaphore_create(0);
        resumeMerge = dispatch_semaphore_create(0);
        dispatch_queue_t writer = dispatch_queue_create("test.merge", DISPATCH_QUEUE_SERIAL);
        dispatch_async(writer, ^{ nvmtl_pc_save(); });
        assert(!dispatch_semaphore_wait(entered, dispatch_time(DISPATCH_TIME_NOW, 5*NSEC_PER_SEC)));
        pvkCreateComputePipelines = mock_compute;
        VkPipeline pipeline;
        VkComputePipelineCreateInfo info = {0};
        assert(nvmtl_pc_compute(&info, &pipeline) == VK_SUCCESS && pipeline);
        dispatch_semaphore_signal(resumeMerge);
        dispatch_sync(writer, ^{});
        entered = nil;
        assert(merges == 3 && calls == 7);
        assert(!flock(fd, LOCK_EX|LOCK_NB));
        pc.queue = dispatch_queue_create("test.pc", DISPATCH_QUEUE_SERIAL);
        inject = 1;
        dispatch_apply(128, DISPATCH_APPLY_AUTO, ^(size_t i) { (void)i; nvmtl_pc_note_created(); });
        usleep(500000);
        dispatch_sync(pc.queue, ^{ assert(!pc.saved); });
        for (int i = 0; i < 60; ++i) {
            __block unsigned attempts;
            dispatch_sync(pc.queue, ^{ attempts = pc.retries; });
            if (attempts) break;
            usleep(100000);
        }
        dispatch_sync(pc.queue, ^{ assert(pc.retries && !pc.saved); });
        assert(!flock(fd, LOCK_UN));
        for (int i = 0; i < 100 && atomic_load(&pc.scheduled); ++i) usleep(100000);
        dispatch_sync(pc.queue, ^{ assert(pc.saved == 129 && calls == 9 && merges == 5); });
        h = nvpc_read(fd, pc.local, &pc.key, 0, 0);
        assert(h);
        free(h);
        put(fd, pc.local, 7);
        nvmtl_pc_save();
        assert(merges == 6 && initial == 7);
        // Short-lived offline trainers must publish even the last PSO before
        // returning. Concurrent producers use the same serial merge writer.
        pc.training = 1;
        uint64_t saved = pc.saved;
        fileImage.words[8] = 19;
        dispatch_apply(4, DISPATCH_APPLY_AUTO, ^(size_t i) { (void)i; nvmtl_pc_note_created(); });
        assert(pc.saved == saved + 4 && !atomic_load(&pc.scheduled));
        h = nvpc_read(fd, pc.local, &pc.key, 0, 0);
        assert(h && ((uint32_t *)(h + 1))[8] == 19);
        free(h);
        pc.training = 0;
        char other[112];
        snprintf(other, sizeof other, "other-%064x.nvpc", 2);
        put(fd, other, 4);
        put(fd, "notes.nvpc", 5);
        NSString *text = [local stringByAppendingPathComponent:[NSString stringWithFormat:@"text-%064x.nvpc", 1]];
        NSData *notes = [@"unrelated" dataUsingEncoding:NSUTF8StringEncoding];
        assert([notes writeToFile:text atomically:NO]);
        nvmtl_pc_trim(fd, 1);
        assert([notes isEqualToData:[NSData dataWithContentsOfFile:text]]);
        assert(faccessat(fd, other, F_OK, 0) && !faccessat(fd, "notes.nvpc", F_OK, 0));
        struct stat st;
        assert(!fstat(sd, &st));
        gSeedRoots[2].dev = st.st_dev;
        gSeedRoots[2].ino = st.st_ino;
        atomic_store(&gSeedRoots[2].ready, 1);
        put(sd, other, 6);
        assert(!rename(local.fileSystemRepresentation, [base stringByAppendingPathComponent:@"old"].fileSystemRepresentation));
        assert(!rename(seed.fileSystemRepresentation, local.fileSystemRepresentation));
        assert(nvmtl_pc_local_fd() < 0);
        nvmtl_pc_save();
        nvmtl_pc_trim(sd, 1);
        assert(!faccessat(sd, other, F_OK, 0) && faccessat(sd, pc.local, F_OK, 0));
        NSString *child = [local stringByAppendingPathComponent:@"child"];
        setenv("NVMTL_VKPCACHE", child.fileSystemRepresentation, 1);
        gPCDirs = nil;
        gPCProbed = NO;
        gPCIndex = 0;
        assert(nvmtl_pc_local_fd() < 0 && faccessat(sd, "child", F_OK, 0) && errno == ENOENT);
        unsetenv("NVMTL_VKPCACHE");
        NSString *first = [base stringByAppendingPathComponent:@"first"];
        NSString *second = [base stringByAppendingPathComponent:@"second"];
        gPCDirs = @[first, second];
        gPCIndex = 0;
        int firstFD = nvmtl_pc_local_fd();
        assert(firstFD >= 0 && !fchmod(firstFD, 0500));
        nvmtl_pc_save();
        assert(!fchmod(firstFD, 0700));
        close(firstFD);
        assert(gPCIndex == 1 && [[NSFileManager defaultManager] fileExistsAtPath:
            [second stringByAppendingPathComponent:@(pc.local)]]);
        // M5: execute-only (0111) parent directory with 0700 cache child must remain readable and writable
        NSString *xparent = [base stringByAppendingPathComponent:@"exec_only_parent"];
        NSString *xchild = [xparent stringByAppendingPathComponent:@"cache"];
        NSString *xfile = [xchild stringByAppendingPathComponent:@"probe.bin"];
        assert([[NSFileManager defaultManager] createDirectoryAtPath:xchild withIntermediateDirectories:YES attributes:nil error:nil]);
        NSData *xbytes = [@"ok" dataUsingEncoding:NSUTF8StringEncoding];
        assert([xbytes writeToFile:xfile atomically:NO]);
        assert(!chmod(xparent.fileSystemRepresentation, 0111));
        NSData *xread = nvmtl_local_read_raw(xfile, 64);
        assert([xread isEqualToData:xbytes]);
        int xdfd = nvmtl_local_walk(xchild, NO);
        assert(xdfd >= 0);
        close(xdfd);
        gPCDirs = @[xchild];
        gPCIndex = 0;
        nvmtl_pc_save();
        assert([[NSFileManager defaultManager] fileExistsAtPath:
            [xchild stringByAppendingPathComponent:@(pc.local)]]);
        assert(!chmod(xparent.fileSystemRepresentation, 0700));
        g_state = -1;
        unsigned prior = calls;
        nvmtl_pc_note_created();
        nvmtl_pc_save();
        assert(!nvmtl_pc_get() && !atomic_load(&pc.scheduled) && calls == prior);

        // Deferred pipeline cache init + async prefetch + inline fallback tests
        {
            VkPhysicalDeviceProperties props = {0};
            props.vendorID = 0x8086;
            props.deviceID = 0x7D55;
            props.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
            props.apiVersion = VK_API_VERSION_1_3;
            props.driverVersion = 777;
            props.pipelineCacheUUID[0] = 0x42;
            NSString *deferDir = [base stringByAppendingPathComponent:@"defer"];
            assert(!mkdir(deferDir.fileSystemRepresentation, 0700));
            setenv("NVMTL_NO_SEED_CACHE", "1", 1);
            gPCDirs = @[deferDir];
            gPCIndex = 0;
            gPCProbed = NO;
            g_state = 1;

            // 1) nvmtl_pc_init defers disk I/O & vkCreatePipelineCache
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            unsigned c0 = creates;
            nvmtl_pc_init(g_dev, &props);
            assert(atomic_load(&pc.loadState) == 1);
            assert(pc.handle == VK_NULL_HANDLE && !pc.queue && creates == c0);

            // 2) nvmtl_vk_pc_prefetch loads asynchronously; concurrent nvmtl_pc_get callers converge
            nvmtl_vk_pc_prefetch();
            VkPipelineCache got[8] = {0};
            VkPipelineCache *gotp = got;
            dispatch_apply(8, DISPATCH_APPLY_AUTO, ^(size_t i) {
                gotp[i] = nvmtl_pc_get();
            });
            assert(atomic_load(&pc.loadState) == 0);
            assert(pc.handle != VK_NULL_HANDLE && pc.queue != nil && creates == c0 + 1);
            for (int i = 0; i < 8; ++i) assert(got[i] == pc.handle);
            // Repeated prefetch is a no-op once loaded
            nvmtl_vk_pc_prefetch();
            assert(creates == c0 + 1);

            // 3) nvmtl_pc_get without prior prefetch loads inline
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            unsigned c1 = creates;
            nvmtl_pc_init(g_dev, &props);
            assert(atomic_load(&pc.loadState) == 1 && creates == c1);
            VkPipelineCache inlineHandle = nvmtl_pc_get();
            assert(inlineHandle != VK_NULL_HANDLE && inlineHandle == pc.handle);
            assert(atomic_load(&pc.loadState) == 0 && pc.queue != nil && creates == c1 + 1);
            unsetenv("NVMTL_NO_SEED_CACHE");

            // 4) NVMTL_SEED_CACHE read-only file override, disable ("0"/""), mismatch, corrupt, local priority, sandbox fallback
            NSString *overrideDir = [base stringByAppendingPathComponent:@"seed_override"];
            assert(!mkdir(overrideDir.fileSystemRepresentation, 0755));
            NSString *seedFile = [overrideDir stringByAppendingPathComponent:@"seed.nvpc"];
            NSString *emptyLocal = [base stringByAppendingPathComponent:@"empty_local"];
            assert(!mkdir(emptyLocal.fileSystemRepresentation, 0700));

            // Capture exact computed pc.key for props (already populated by nvmtl_pc_run_load above)
            nvpc_key mtlKey = pc.key;
            struct { nvpc_header header; uint32_t words[9]; } seedImg = {0};
            seedImg.words[0] = 32;
            seedImg.words[1] = 1;
            seedImg.words[2] = mtlKey.vendor;
            seedImg.words[3] = mtlKey.device;
            memcpy(seedImg.words + 4, mtlKey.uuid, 16);
            seedImg.words[8] = 42;
            assert(nvpc_pack(&seedImg.header, &mtlKey, sizeof seedImg.words));
            assert(!nvmtl_cf_write(seedFile.fileSystemRepresentation, &seedImg,
                                   sizeof(nvpc_header) + sizeof seedImg.words));
            assert(!chmod(seedFile.fileSystemRepresentation, 0444));

            // 4a) Valid NVMTL_SEED_CACHE file hit when local writable cache misses
            setenv("NVMTL_SEED_CACHE", seedFile.fileSystemRepresentation, 1);
            gPCDirs = @[emptyLocal];
            gPCIndex = 0;
            gPCProbed = NO;
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            unsigned mBefore = merges;
            nvmtl_pc_init(g_dev, &props);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 42 && merges == mBefore);
            check_seed_feedback();

            assert(deniedDefault == 1 && nvmtl_pc_seed_fd() < 0);
            // 4b) NVMTL_SEED_CACHE=0 and "" explicitly disable seed lookup
            const char *offVals[2] = { "0", "" };
            for (size_t oi = 0; oi < 2; ++oi) {
                setenv("NVMTL_SEED_CACHE", offVals[oi], 1);
                mock_destroy(g_dev, pc.handle, NULL);
                pc.handle = VK_NULL_HANDLE;
                pc.queue = nil;
                nvmtl_pc_init(g_dev, &props);
                assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 0);
                assert(!pc.seedFeedback);
            }

            // 4c) Cross-GPU (BMG 0xE20B) device mismatch gracefully ignored, seed file untouched
            VkPhysicalDeviceProperties bmgProps = props;
            bmgProps.deviceID = 0xE20B;
            setenv("NVMTL_SEED_CACHE", seedFile.fileSystemRepresentation, 1);
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            nvmtl_pc_init(g_dev, &bmgProps);
            assert(!pc.seedFeedback);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 0);
            assert(!pc.seedFeedback);
            assert(!access(seedFile.fileSystemRepresentation, F_OK));

            // A matching cache on an older API must take the original path.
            VkPhysicalDeviceProperties oldAPI = props;
            oldAPI.apiVersion = VK_API_VERSION_1_2;
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            nvmtl_pc_init(g_dev, &oldAPI);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 42 && !pc.seedFeedback);

            // 4d) Read-only sandbox (no writable local dir): seed still serves pipelines with zero writes
            gPCDirs = @[];
            gPCIndex = 0;
            gPCProbed = YES;
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            nvmtl_pc_init(g_dev, &props);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 42 && pc.queue == nil);

            // 4e) Writable local cache has priority over seed (local=99 primary, seed=42 merged)
            int efd = open(emptyLocal.fileSystemRepresentation, O_RDONLY | O_DIRECTORY);
            assert(efd >= 0);
            seedImg.words[8] = 99;
            assert(nvpc_pack(&seedImg.header, &mtlKey, sizeof seedImg.words));
            assert(!nvmtl_cf_write_at(efd, pc.local, &seedImg,
                                      sizeof(nvpc_header) + sizeof seedImg.words));
            close(efd);
            gPCDirs = @[emptyLocal];
            gPCIndex = 0;
            gPCProbed = NO;
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            unsigned cPri = creates, mPri = merges;
            nvmtl_pc_init(g_dev, &props);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE);
            assert(creates == cPri + 2 && history[cPri] == 99 && history[cPri + 1] == 42 && merges == mPri + 1);

            // 4f) Directory override falls back to seed.nvpc
            gPCDirs = @[];
            gPCIndex = 0;
            gPCProbed = YES;
            setenv("NVMTL_SEED_CACHE", overrideDir.fileSystemRepresentation, 1);
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            nvmtl_pc_init(g_dev, &props);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 42);

            // 4g) Missing / corrupt seed gracefully ignored without unlinking seed
            setenv("NVMTL_SEED_CACHE", [overrideDir stringByAppendingPathComponent:@"missing.nvpc"].fileSystemRepresentation, 1);
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            nvmtl_pc_init(g_dev, &props);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 0);

            assert(!chmod(seedFile.fileSystemRepresentation, 0644));
            assert(!truncate(seedFile.fileSystemRepresentation, 8));
            setenv("NVMTL_SEED_CACHE", seedFile.fileSystemRepresentation, 1);
            mock_destroy(g_dev, pc.handle, NULL);
            pc.handle = VK_NULL_HANDLE;
            pc.queue = nil;
            nvmtl_pc_init(g_dev, &props);
            assert(nvmtl_pc_get() != VK_NULL_HANDLE && initial == 0 && !access(seedFile.fileSystemRepresentation, F_OK));

            unsetenv("NVMTL_SEED_CACHE");
        }

        close(sd);
        close(fd);
        assert([[NSFileManager defaultManager] removeItemAtPath:base error:nil]);
        puts("pipeline cache passed");
    }
}
