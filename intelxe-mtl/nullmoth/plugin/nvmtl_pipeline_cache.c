// Included by nvmtl_vk.c. Like g_dev, the published cache lives until process
// exit (reset replaces only the queue). flags=0 keeps Vulkan synchronization
// enabled. After publication the shared handle is only a merge source.
#include "nvmtl_pipeline_cache.h"
#include <sys/file.h>
#include <dirent.h>
static int nvmtl_table_ubo(void);
static struct {
    PFN_vkCreatePipelineCache create;
    PFN_vkGetPipelineCacheData data;
    PFN_vkMergePipelineCaches merge;
    PFN_vkDestroyPipelineCache destroy;
    VkPipelineCache handle;
    nvpc_key key;
    char seed[70];
    char local[112];
    dispatch_queue_t queue;
    int training; // explicit, private offline capture only
    int seedFeedback;
    _Atomic int loadState; // 0 = ready/off, 1 = deferred, 2 = loading
    _Atomic uint64_t dirty, last;
    _Atomic int scheduled;
    uint64_t saved; // writer only
    uint64_t retryGen;
    unsigned retries;
} pc;
static pthread_mutex_t g_pc_load_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pc_load_cond = PTHREAD_COND_INITIALIZER;

#define NVPC_TAG "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"
static void nvmtl_pc_load(int seedfd, int localfd, const char *seedname, int root);
static void nvmtl_pc_load_seed_hdr(nvpc_header *seed, int localfd, const char *seed_src);

// Resolve read-only prewarmed pipeline seed cache:
// 1) NVMTL_SEED_CACHE="" or "0" disables pipeline seed lookup.
// 2) NVMTL_SEED_CACHE=/path/to/seed.nvpc (or dir) overrides system defaults (unprivileged only).
// 3) Default system fallback:
//    - /Library/GPUBundles/nvmtl/vkpcache/<hash>.nvpc, then seed.nvpc (root-owned)
//    - /Library/Application Support/NVMTL/seed.nvpc (root-owned)
static nvpc_header *nvmtl_pc_read_seed(const nvpc_key *k, const char *hashname, const char **src_out)
{
    if (src_out) *src_out = NULL;
    // Always bind default system seed directories before local dir selection.
    int vkSeedFd = nvmtl_pc_seed_fd();
    int appSupFd = nvmtl_pc_default_seed_nvpc_fd();

    const char *no_seed = getenv("NVMTL_NO_SEED_CACHE");
    if (no_seed && !strcmp(no_seed, "1")) return NULL;

    const char *env = getenv("NVMTL_SEED_CACHE");
    if (env != NULL) {
        if (!env[0] || !strcmp(env, "0")) return NULL;
        if (nvmtl_env_privileged()) return NULL;
        nvpc_header *h = nvpc_read_seed_override(env, hashname, k);
        if (h && src_out) *src_out = "override";
        return h;
    }

    if (vkSeedFd >= 0) {
        nvpc_header *h = nvpc_read(vkSeedFd, hashname, k, 1, 0);
        if (h) { if (src_out) *src_out = "vkpcache"; return h; }
        h = nvpc_read(vkSeedFd, "seed.nvpc", k, 1, 0);
        if (h) { if (src_out) *src_out = "vkpcache/seed.nvpc"; return h; }
    }
    if (appSupFd >= 0) {
        nvpc_header *h = nvpc_read(appSupFd, "seed.nvpc", k, 1, 0);
        if (h) { if (src_out) *src_out = "seed.nvpc"; return h; }
    }
    return NULL;
}

static void nvmtl_pc_run_load(void)
{
    nvpc_digest(pc.key.env, (uint32_t[]){g_dbuf, nvmtl_table_ubo(), g_cs_simd, g_pstat});
    uint8_t hash[32];
    CC_SHA256(&pc.key, sizeof pc.key, hash);
    char tag[33];
    for (int i = 0; i < 32; ++i) snprintf(pc.seed + 2*i, 3, "%02x", hash[i]);
    strcpy(pc.seed + 64, ".nvpc");
    strlcpy(tag, getprogname(), sizeof tag);
    for (char *c = tag; *c; ++c) if (!strchr(NVPC_TAG, *c)) *c = '_';
    snprintf(pc.local, sizeof pc.local, "%s-%s", tag, pc.seed);
    const char *seed_src = NULL;
    nvpc_header *seed = nvmtl_pc_read_seed(&pc.key, pc.seed, &seed_src);
    int fd = nvmtl_pc_local_fd();
    pc.seedFeedback = pc.seedFeedback && seed && fd >= 0;
    nvmtl_pc_load_seed_hdr(seed, fd, seed_src);
    pc.training = fd >= 0 && getenv("NVMTL_VKPCACHE") && nvmtl_profile_dir() >= 0;
    if (fd >= 0) {
        close(fd);
        if (pc.handle) pc.queue = dispatch_queue_create("nvmtl.vkpcache",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    }
    pthread_mutex_lock(&g_pc_load_lock);
    atomic_store_explicit(&pc.loadState, 0, memory_order_release);
    pthread_cond_broadcast(&g_pc_load_cond);
    pthread_mutex_unlock(&g_pc_load_lock);
}

static void nvmtl_pc_ensure_loaded(void)
{
    if (atomic_load_explicit(&pc.loadState, memory_order_acquire) == 0) return;
    pthread_mutex_lock(&g_pc_load_lock);
    int st = atomic_load_explicit(&pc.loadState, memory_order_acquire);
    if (st == 1) {
        atomic_store_explicit(&pc.loadState, 2, memory_order_release);
        pthread_mutex_unlock(&g_pc_load_lock);
        nvmtl_pc_run_load();
        return;
    }
    while (atomic_load_explicit(&pc.loadState, memory_order_acquire) == 2)
        pthread_cond_wait(&g_pc_load_cond, &g_pc_load_lock);
    pthread_mutex_unlock(&g_pc_load_lock);
}

void nvmtl_vk_pc_prefetch(void)
{
    if (atomic_load_explicit(&g_state, memory_order_acquire) != 1) return;
    if (atomic_load_explicit(&pc.loadState, memory_order_acquire) != 1) return;
    pthread_mutex_lock(&g_pc_load_lock);
    if (atomic_load_explicit(&pc.loadState, memory_order_acquire) == 1) {
        atomic_store_explicit(&pc.loadState, 2, memory_order_release);
        pthread_mutex_unlock(&g_pc_load_lock);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            nvmtl_pc_run_load();
        });
        return;
    }
    pthread_mutex_unlock(&g_pc_load_lock);
}

static VkPipelineCache nvmtl_pc_get(void)
{
    if (atomic_load_explicit(&g_state, memory_order_acquire) != 1) return VK_NULL_HANDLE;
    if (__builtin_expect(atomic_load_explicit(&pc.loadState, memory_order_acquire) != 0, 0))
        nvmtl_pc_ensure_loaded();
    return atomic_load_explicit(&g_state, memory_order_acquire) == 1 ? pc.handle : VK_NULL_HANDLE;
}

static VkPipelineCache nvmtl_pc_create(const nvpc_header *h)
{
    VkPipelineCacheCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = h ? h->bytes : 0, .pInitialData = h ? h + 1 : NULL
    };
    VkPipelineCache c = VK_NULL_HANDLE;
    return pc.create(g_dev, &info, NULL, &c) == VK_SUCCESS ? c : VK_NULL_HANDLE;
}

static int nvmtl_pc_merge_initial(const nvpc_header *h)
{
    VkPipelineCache tmp = nvmtl_pc_create(h);
    if (!tmp) return 0;
    VkResult r = pc.merge(g_dev, pc.handle, 1, &tmp);
    pc.destroy(g_dev, tmp, NULL);
    return r == VK_SUCCESS;
}

static void nvmtl_pc_load_seed_hdr(nvpc_header *seed, int localfd, const char *seed_src)
{
    int locked = localfd >= 0 && !flock(localfd, LOCK_EX | LOCK_NB);
    nvpc_header *local = localfd < 0 ? NULL : nvpc_read(localfd, pc.local, &pc.key, 0, locked);
    if (locked) flock(localfd, LOCK_UN);
    pc.handle = nvmtl_pc_create(local ?: seed);
    if (pc.handle && local && seed && !nvmtl_pc_merge_initial(seed)) {
        pc.destroy(g_dev, pc.handle, NULL);
        pc.handle = VK_NULL_HANDLE;
    }
    if (pc.handle) {
        if (seed && seed_src)
            nvlog("vkpcache: seed=%llu (%s) local=%llu", (unsigned long long)seed->bytes,
                  seed_src, (unsigned long long)(local ? local->bytes : 0));
        else
            nvlog("vkpcache: seed=%llu local=%llu%s", (unsigned long long)(seed ? seed->bytes : 0),
                  (unsigned long long)(local ? local->bytes : 0), !seed && !local ? " empty" : "");
    }
    free(seed);
    free(local);
}

static void nvmtl_pc_load(int seedfd, int localfd, const char *seedname, int root)
{
    nvpc_header *seed = seedfd < 0 ? NULL : nvpc_read(seedfd, seedname, &pc.key, root, 0);
    nvmtl_pc_load_seed_hdr(seed, localfd, NULL);
}

static int nvmtl_pc_entry(const char *s)
{
    size_t n = strspn(s, NVPC_TAG);
    return n && n <= 32 && s[n] == '-' && strspn(s+n+1, "0123456789abcdef") == 64 &&
           !strcmp(s+n+65, ".nvpc");
}

static int nvmtl_pc_is_ours(int dir, const char *name, struct stat *st)
{
    if (!nvmtl_pc_entry(name)) return 0;
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    nvpc_header h;
    int ok = !fstat(fd, st) && S_ISREG(st->st_mode) && st->st_nlink == 1 &&
        read(fd, &h, sizeof h) == sizeof h && !memcmp(h.key.magic, "NVPC", 4) &&
        h.key.version == 1 && h.key.headerBytes == sizeof h && h.bytes >= 32 &&
        h.bytes <= NVPC_MAX && (uint64_t)st->st_size == sizeof h + h.bytes + NVMTL_CF_FOOTER;
    close(fd);
    return ok;
}

// Directory flock serializes trim with all publishers. Keep the newest
// snapshot and evict oldest first, with constant space even in a shared dir.
static void nvmtl_pc_trim(int fd, uint64_t cap)
{
    if (nvmtl_seed_reserved_fd(fd)) return;
    int copy = dup(fd);
    if (copy < 0) return;
    DIR *d = fdopendir(copy);
    if (!d) { close(copy); return; }
    for (;;) {
        rewinddir(d);
        uint64_t total = 0;
        time_t oldest = 0;
        char victim[112] = "";
        struct dirent *e;
        while ((e = readdir(d))) {
            struct stat st;
            if (!nvmtl_pc_is_ours(fd, e->d_name, &st)) continue;
            total += st.st_size;
            if (strcmp(e->d_name, pc.local) && (!*victim || st.st_mtime < oldest)) {
                oldest = st.st_mtime;
                strlcpy(victim, e->d_name, sizeof victim);
            }
        }
        struct stat check;
        if (total <= cap || !*victim || !nvmtl_pc_is_ours(fd, victim, &check) || unlinkat(fd, victim, 0)) break;
    }
    closedir(d);
}

static nvpc_header *nvmtl_pc_snapshot(VkPipelineCache cache)
{
    for (int i = 0; i < 3 && nvmtl_pc_get(); ++i) {
        size_t n = 0;
        VkResult r = pc.data(g_dev, cache, &n, NULL);
        if (r == VK_INCOMPLETE) continue;
        if (r != VK_SUCCESS || n < 32 || n > NVPC_MAX) break;
        nvpc_header *h = malloc(sizeof *h + n);
        if (!h) break;
        size_t size = n;
        r = nvmtl_pc_get() ? pc.data(g_dev, cache, &size, h + 1) : VK_ERROR_DEVICE_LOST;
        if (r == VK_SUCCESS && size <= n && nvpc_pack(h, &pc.key, size)) return h;
        free(h);
        if (r != VK_INCOMPLETE) break;
    }
    return NULL;
}

// Even our last snapshot may contain entries imported only into a temporary
// destination. Preserve them on subsequent saves (VUID-10202).
static int nvmtl_pc_publish(int fd)
{
    uint64_t gen = atomic_load(&pc.dirty);
    nvpc_header *old = nvpc_read(fd, pc.local, &pc.key, 0, 1);
    VkPipelineCache dst = VK_NULL_HANDLE;
    if (old) {
        if (nvmtl_pc_get()) dst = nvmtl_pc_create(old);
        free(old);
        if (!dst) return EIO;
        if (!nvmtl_pc_get() || pc.merge(g_dev, dst, 1, &pc.handle) != VK_SUCCESS) {
            pc.destroy(g_dev, dst, NULL);
            return EIO;
        }
    } else {
        int err = errno;
        struct stat st;
        if (err == EACCES || err == EPERM) return err;
        if (!fstatat(fd, pc.local, &st, AT_SYMLINK_NOFOLLOW)) return EIO;
        if (errno != ENOENT) return errno;
    }
    nvpc_header *h = nvmtl_pc_snapshot(dst ?: pc.handle);
    if (dst) pc.destroy(g_dev, dst, NULL);
    if (!h) return EIO;
    int err = nvmtl_pc_get() && !nvmtl_seed_reserved_fd(fd) ?
        nvmtl_cf_write_at(fd, pc.local, h, sizeof *h + h->bytes) : EROFS;
    free(h);
    if (!err) {
        pc.saved = gen;
        nvmtl_pc_trim(fd, 128ull << 20);
    }
    return err;
}

// Only directory lock contention warrants a delayed retry.
static int nvmtl_pc_save(void)
{
    while (nvmtl_pc_get()) {
        int fd = nvmtl_pc_local_fd();
        if (fd < 0) break;
        int locked = !flock(fd, LOCK_EX | LOCK_NB);
        int err = locked ? nvmtl_pc_publish(fd) : errno;
        close(fd);
        if (!locked && (err == EWOULDBLOCK || err == EAGAIN)) return 1;
        if (!nvmtl_pc_refused(err)) break;
    }
    return 0;
}

static uint64_t nvmtl_pc_now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
static uint64_t nvmtl_pc_due(uint64_t start, uint64_t last)
{
    return MIN(start + 15ull*NSEC_PER_SEC, last + 2ull*NSEC_PER_SEC);
}

static void nvmtl_pc_schedule(uint64_t start, uint64_t delay)
{
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay), pc.queue, ^{
        uint64_t now = nvmtl_pc_now();
        uint64_t due = nvmtl_pc_due(start, atomic_load(&pc.last));
        if (now < due) { nvmtl_pc_schedule(start, due - now); return; }
        uint64_t attempted = atomic_load(&pc.dirty);
        if (pc.retryGen != attempted) { pc.retryGen = attempted; pc.retries = 0; }
        if (nvmtl_pc_save() && pc.retries < 4) {
            ++pc.retries;
            nvmtl_pc_schedule(start, (pc.retries == 1 ? 1ull : 2ull) * NSEC_PER_SEC);
            return;
        }
        atomic_store(&pc.scheduled, 0);
        // Re-arm for arrivals during I/O, but don't spin after a failed store.
        uint64_t current = atomic_load(&pc.dirty);
        if (current != attempted && current != pc.saved && !atomic_exchange(&pc.scheduled, 1))
            nvmtl_pc_schedule(nvmtl_pc_now(), 2ull*NSEC_PER_SEC);
    });
}

static void nvmtl_pc_note_created(void)
{
    if (!nvmtl_pc_get() || !pc.queue) return;
    // Short-lived training clients can terminate before the normal debounce
    // expires. Publish their last successful PSO through the same serial
    // merge/validation path. Never make ordinary clients wait for disk I/O.
    if (pc.training) {
        dispatch_sync(pc.queue, ^{
            uint64_t generation = atomic_fetch_add(&pc.dirty, 1) + 1;
            if (nvmtl_pc_save() || pc.saved != generation)
                nvlog("vkpcache: training snapshot incomplete for %s", pc.local);
        });
        return;
    }
    uint64_t now = nvmtl_pc_now();
    atomic_store(&pc.last, now);
    atomic_fetch_add(&pc.dirty, 1);
    if (!atomic_exchange(&pc.scheduled, 1)) nvmtl_pc_schedule(now, 2ull*NSEC_PER_SEC);
}

// A successful create can be a lookup in the application-provided cache.
// Re-publishing a multi-MiB seed on every such process needlessly takes the
// directory lock and serializes the cache. Only whole-pipeline feedback counts.
static int nvmtl_pc_request_feedback(VkPipelineCache cache, const void *next,
                                     VkPipelineCreationFeedbackCreateInfo *request,
                                     VkPipelineCreationFeedback *result)
{
    // Leave caller-owned pNext chains intact. Trainers need the merged image
    // even when their last pipeline was already present in the input seed.
    if (!cache || next || !pc.seedFeedback || pc.training || cache != pc.handle) return 0;
    *request = (VkPipelineCreationFeedbackCreateInfo){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO,
        .pPipelineCreationFeedback = result
    };
    return 1;
}

static void nvmtl_pc_note_result(VkResult status, const VkPipelineCreationFeedback *feedback)
{
    const VkPipelineCreationFeedbackFlags hit = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
        VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT;
    if (status == VK_SUCCESS && (feedback->flags & hit) != hit) nvmtl_pc_note_created();
}

static int nvmtl_pc_options_in(const char *tmp)
{
    if (getenv("MESA_SPIRV_READ_PATH") || getenv("INTEL_SHADER_ASM_READ_PATH") ||
        getenv("ANV_OPTIONS_FILE") || getenv("MESA_OPTIONS_FILE") || getenv("ANV_OPTS")) return 1;
    char path[256];
    struct stat sb;
    snprintf(path, sizeof path, "%s/mesa-options-%s", tmp, getprogname());
    if (!lstat(path, &sb)) return 1;
    // App sandboxes deny /tmp with EPERM/EACCES; Mesa cannot read /tmp option overrides there either.
    if (errno != ENOENT && errno != EPERM && errno != EACCES) return 1;
    DIR *d = opendir(tmp);
    if (!d) return (errno == EPERM || errno == EACCES || errno == ENOENT) ? 0 : 1;
    errno = 0;
    struct dirent *e;
    while ((e = readdir(d)) && strncmp(e->d_name, "anv_opts", 8)) {}
    int found = e != NULL || (errno != 0 && errno != EPERM && errno != EACCES);
    closedir(d);
    return found;
}
static int nvmtl_pc_options(void) { return nvmtl_pc_options_in("/tmp"); }

static int nvmtl_pc_early_options;

static void nvmtl_pc_init(VkDevice dev, const VkPhysicalDeviceProperties *p)
{
    const char *off = getenv("NVMTL_NO_VKPCACHE");
    if (off && !strcmp(off, "1")) return;
#define PC_LOAD(field, fn) if (!(pc.field = (PFN_##fn)pvkGetDeviceProcAddr(dev, #fn))) return
    PC_LOAD(create, vkCreatePipelineCache);
    PC_LOAD(data, vkGetPipelineCacheData);
    PC_LOAD(merge, vkMergePipelineCaches);
    PC_LOAD(destroy, vkDestroyPipelineCache);
#undef PC_LOAD
    if (nvmtl_pc_early_options || nvmtl_pc_options()) {
        nvlog("vkpcache: persistence disabled for external shaders or uncertain Mesa options");
        pc.handle = nvmtl_pc_create(NULL);
        return;
    }
    pc.key = (nvpc_key){ {'N','V','P','C'}, 1, sizeof(nvpc_header), p->vendorID, p->deviceID, p->driverVersion, {0}, {0} };
    pc.seedFeedback = p->vendorID == 0x8086 && p->deviceID == 0x7D55 &&
        p->deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU && p->apiVersion >= VK_API_VERSION_1_3;
    memcpy(pc.key.uuid, p->pipelineCacheUUID, 16);
    // Defer translator probing (nvmtl_table_ubo -> dlopen + SHA256 of libnvmtl_translate.dylib,
    // ~42 ms) and reading/deserializing the multi-MB seed/local pipeline caches (~100 ms) until
    // a shader library is loaded (nvmtl_vk_pc_prefetch) or the first pipeline is created
    // (nvmtl_pc_get). Blit-only / VideoToolbox / Metal-query processes pay 0 ms and 0 MB;
    // shader-using apps overlap cache loading with AIR translation.
    pthread_mutex_lock(&g_pc_load_lock);
    while (atomic_load_explicit(&pc.loadState, memory_order_acquire) == 2)
        pthread_cond_wait(&g_pc_load_cond, &g_pc_load_lock);
    atomic_store_explicit(&pc.loadState, 1, memory_order_release);
    pthread_mutex_unlock(&g_pc_load_lock);
}
