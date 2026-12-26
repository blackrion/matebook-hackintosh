#ifndef NVMTL_SEED_CACHE_H
#define NVMTL_SEED_CACHE_H
#include "nvmtl_cache_file.h"
#include "nvmtl_fspath.h"

#ifndef NVMTL_SPVCACHE_DIR
#define NVMTL_SPVCACHE_DIR "/Library/GPUBundles/nvmtl/spvcache"
#endif
#ifndef NVMTL_AIRCACHE_DIR
#define NVMTL_AIRCACHE_DIR "/Library/GPUBundles/nvmtl/aircache"
#endif

#ifndef NVMTL_VKPCACHE_DIR
#define NVMTL_VKPCACHE_DIR "/Library/GPUBundles/nvmtl/vkpcache"
#endif
#ifndef NVMTL_SEED_NVPC_DIR
#define NVMTL_SEED_NVPC_DIR "/Library/Application Support/NVMTL"
#endif

// Each dispatch_once binding caches its own failed open (fd == -1).
// Later sandbox denials on bound AIR/SPV roots affect only that source.
static _Atomic int gSeedDenied[2];
static void nvmtl_seed_error(int source, int err) {
    if ((err == EACCES || err == EPERM) && !atomic_exchange(&gSeedDenied[source], 1))
        nvlog("shader cache: disabling denied %s seed reads", source ? "SPV" : "AIR");
}

typedef struct { int fd; BOOL require_root; dev_t dev; ino_t ino; _Atomic int ready; } nvmtl_seed_root;
static nvmtl_seed_root gSeedRoots[4] = {
    { -1, NO, 0, 0, 0 }, { -1, NO, 0, 0, 0 }, { -1, NO, 0, 0, 0 }, { -1, NO, 0, 0, 0 }
};

// Walk from / with no symlink traversal. Each lookup uses the parent just verified.
static int nvmtl_seed_open_dir_impl(const char *path, BOOL require_root, BOOL report_error,
                                    dev_t *devOut, ino_t *inoOut) {
    if (!path || *path != '/') return -1;
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    int fd = open("/", flags);
    char components[PATH_MAX];
    strlcpy(components, path, sizeof components);
    char *rest = components;
    for (;;) {
        if (fd < 0) { if (report_error && (errno == EPERM || errno == EACCES)) nvlog("shader cache: denied seed directory %s", path); return -1; }
        struct stat sb;
        if (fstat(fd, &sb)) { if (report_error && (errno == EPERM || errno == EACCES)) nvlog("shader cache: denied seed directory %s", path); close(fd); return -1; }
        if (!S_ISDIR(sb.st_mode) || (sb.st_mode & 0022) || (require_root && sb.st_uid != 0)) {
            if (report_error) nvlog("shader cache: disabling untrusted seed directory %s", path);
            close(fd);
            return -1;
        }
        char *part;
        do { part = strsep(&rest, "/"); } while (part && !*part);
        if (!part) {
            if (devOut) *devOut = sb.st_dev;
            if (inoOut) *inoOut = sb.st_ino;
            return fd;
        }
        int next = openat(fd, part, flags);
        int saved = errno;
        close(fd);
        fd = next;
        errno = saved;
    }
}

static int nvmtl_seed_open_dir(const char *path, BOOL require_root, dev_t *devOut, ino_t *inoOut) {
    return nvmtl_seed_open_dir_impl(path, require_root, YES, devOut, inoOut);
}

static const nvmtl_seed_root *nvmtl_seed_dir(BOOL spv) {
    static dispatch_once_t once[2];
    nvmtl_seed_root *root = &gSeedRoots[spv];
    dispatch_once(&once[spv], ^{
        root->fd = -1;
        const char *off = getenv("NVMTL_NO_SEED_CACHE");
        const char *override = getenv(spv ? "NVMTL_SEED_SPVCACHE" : "NVMTL_SEED_AIRCACHE");
        if ((off && !strcmp(off, "1")) || atomic_load(&gSeedDenied[spv])) return;
        if (!override && getenv(spv ? "NVMTL_SPVCACHE" : "NVMTL_AIRCACHE")) return;
        NSString *dir = override ? @(override) : (spv ? @NVMTL_SPVCACHE_DIR : @NVMTL_AIRCACHE_DIR);
        nvmtl_fspath_buf buf;
        root->require_root = !override;
        dev_t d = 0; ino_t ino = 0;
        int fd = nvmtl_seed_open_dir(nvmtl_fspath(dir, &buf), root->require_root, &d, &ino);
        if (fd >= 0) {
            root->dev = d;
            root->ino = ino;
            root->fd = fd;
            atomic_store_explicit(&root->ready, 1, memory_order_release);
        }
    });
    return atomic_load(&gSeedDenied[spv]) || !atomic_load_explicit(&root->ready, memory_order_acquire) ? NULL : root;
}

static BOOL nvmtl_seed_matches_bound(const struct stat *st) {
    if (!st) return NO;
    for (int i = 0; i < 4; i++) {
        if (atomic_load_explicit(&gSeedRoots[i].ready, memory_order_acquire) &&
            st->st_dev == gSeedRoots[i].dev && st->st_ino == gSeedRoots[i].ino) return YES;
    }
    return NO;
}

// Resolve relative paths against cwd so callers cannot alias a seed root via chdir + relative name.
static NSString *nvmtl_seed_abs_path(NSString *dir) {
    if (!dir.length) return nil;
    if (![dir isAbsolutePath]) {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) return nil;
        dir = [@(cwd) stringByAppendingPathComponent:dir];
    }
    return dir.stringByStandardizingPath.stringByResolvingSymlinksInPath;
}

static BOOL nvmtl_seed_reserved(NSString *dir) {
    NSString *path = nvmtl_seed_abs_path(dir);
    if (!path.length) return YES;
    static NSArray *roots;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSMutableArray *paths = [NSMutableArray arrayWithObjects:@NVMTL_AIRCACHE_DIR, @NVMTL_SPVCACHE_DIR,
                                 @NVMTL_VKPCACHE_DIR, @NVMTL_SEED_NVPC_DIR, nil];
        for (NSString *key in @[@"NVMTL_SEED_AIRCACHE", @"NVMTL_SEED_SPVCACHE"]) {
            const char *e = getenv(key.UTF8String);
            if (e && *e) [paths addObject:@(e)];
        }
        const char *seedFileOrDir = getenv("NVMTL_SEED_CACHE");
        if (seedFileOrDir && *seedFileOrDir == '/') {
            struct stat ssb;
            if (!stat(seedFileOrDir, &ssb) && S_ISDIR(ssb.st_mode)) [paths addObject:@(seedFileOrDir)];
        }
        NSMutableArray *resolved = [NSMutableArray new];
        for (NSString *p in paths) {
            NSString *abs = nvmtl_seed_abs_path(p);
            if (abs.length) [resolved addObject:abs];
        }
        roots = resolved;
    });
    for (NSString *root in roots)
        if ([path caseInsensitiveCompare:root] == NSOrderedSame ||
            [path.lowercaseString hasPrefix:[root.lowercaseString stringByAppendingString:@"/"]]) return YES;
    nvmtl_fspath_buf pb;
    const char *pc = nvmtl_fspath(path, &pb);
    struct stat cur;
    if (pc && !stat(pc, &cur)) {
        if (nvmtl_seed_matches_bound(&cur)) return YES;
        for (NSString *root in roots) {
            nvmtl_fspath_buf rb;
            const char *rc = nvmtl_fspath(root, &rb);
            struct stat rs;
            if (rc && !stat(rc, &rs) && cur.st_dev == rs.st_dev && cur.st_ino == rs.st_ino) return YES;
        }
    }
    return NO;
}

static unsigned nvmtl_seed_reserved_stats(struct stat out[7]) {
    const char *seedDir = getenv("NVMTL_SEED_CACHE");
    struct stat ssb;
    if (!seedDir || *seedDir != '/' || stat(seedDir, &ssb) != 0 || !S_ISDIR(ssb.st_mode)) seedDir = NULL;
    const char *cands[7] = { NVMTL_VKPCACHE_DIR, NVMTL_SEED_NVPC_DIR, NVMTL_AIRCACHE_DIR, NVMTL_SPVCACHE_DIR,
                             getenv("NVMTL_SEED_AIRCACHE"), getenv("NVMTL_SEED_SPVCACHE"), seedDir };
    unsigned n = 0;
    for (int i = 0; i < 7; i++)
        if (cands[i] && *cands[i] && !stat(cands[i], &out[n])) n++;
    return n;
}

static BOOL nvmtl_seed_fd_matches(int dfd, const struct stat *rstats, unsigned nr) {
    if (dfd < 0) return YES;
    struct stat ds;
    if (fstat(dfd, &ds)) return YES;
    if (nvmtl_seed_matches_bound(&ds)) return YES;
    for (unsigned i = 0; i < nr; i++)
        if (ds.st_dev == rstats[i].st_dev && ds.st_ino == rstats[i].st_ino) return YES;
    return NO;
}

static BOOL nvmtl_seed_reserved_fd(int dfd) {
    struct stat rstats[7];
    unsigned nr = nvmtl_seed_reserved_stats(rstats);
    return nvmtl_seed_fd_matches(dfd, rstats, nr);
}

typedef struct { char magic[8]; uint64_t dev, ino, size; int64_t mts, mtn, cts, ctn; uint8_t edge[32], key[32]; } nvmtl_lk1_rec;
#define NVMTL_SEED_SPV_MAX (32u << 20)

static BOOL nvmtl_seed_has_spv(NSString *name) {
    if (!name.length || [name containsString:@"/"]) return NO;
    const nvmtl_seed_root *root = nvmtl_seed_dir(YES);
    nvmtl_fspath_buf buf;
    const char *p = root ? nvmtl_fspath(name, &buf) : NULL;
    if (!p) return NO;
    struct stat sb;
    if (fstatat(root->fd, p, &sb, AT_SYMLINK_NOFOLLOW)) { nvmtl_seed_error(YES, errno); return NO; }
    return nvmtl_cf_trusted(&sb, NVMTL_SEED_SPV_MAX, root->require_root) &&
           sb.st_size >= NVMTL_CF_FOOTER + 20 &&
           (((size_t)sb.st_size - NVMTL_CF_FOOTER) % 4) == 0;
}

static NSData *nvmtl_seed_read(NSString *name, BOOL spv) {
    if (!name.length || [name containsString:@"/"]) return nil;
    const nvmtl_seed_root *root = nvmtl_seed_dir(spv);
    nvmtl_fspath_buf buf;
    const char *p = root ? nvmtl_fspath(name, &buf) : NULL;
    if (!p) return nil;
    size_t limit = spv ? NVMTL_SEED_SPV_MAX : [name hasSuffix:@".ll"] ? (64u << 20) :
                   [name hasSuffix:@".plist"] ? (16u << 20) : sizeof(nvmtl_lk1_rec);
    size_t n = 0;
    uint8_t *bytes = nvmtl_cf_read_at(root->fd, p, limit, root->require_root, &n, NULL,
                                      spv ? NVMTL_CF_SEED : NVMTL_CF_RAW_SEED);
    if (!bytes) { nvmtl_seed_error(spv, errno); return nil; }
    return [NSData dataWithBytesNoCopy:bytes length:n freeWhenDone:YES];
}

// Check each opened ancestor before looking up or creating its child.
// Intermediate ancestors use O_SEARCH so execute-only (0111) sandbox parents remain traversable.
static int nvmtl_local_walk(NSString *dir, BOOL create) {
    NSString *abs = nvmtl_seed_abs_path(dir);
    nvmtl_fspath_buf buf;
    if (!abs || nvmtl_seed_reserved(abs) || !nvmtl_fspath(abs, &buf) || buf.p[0] != '/') {
        errno = EROFS;
        return -1;
    }
    const int walk_flags = O_SEARCH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    const int final_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    // Foundation can abbreviate /private/tmp and /private/var back to
    // their symlink aliases, especially with a still-missing final component.
    if ([abs hasPrefix:@"/tmp/"] || [abs hasPrefix:@"/var/"] ||
        [abs isEqualToString:@"/tmp"] || [abs isEqualToString:@"/var"]) {
        if (!nvmtl_fspath([@"/private" stringByAppendingString:abs], &buf)) return -1;
    }
    struct stat rstats[7];
    unsigned nr = nvmtl_seed_reserved_stats(rstats);
    char *rest = buf.p;
    const char *peek = rest;
    while (peek && *peek == '/') peek++;
    int fd = open("/", (!peek || !*peek) ? final_flags : walk_flags);
    while (fd >= 0) {
        if (nvmtl_seed_fd_matches(fd, rstats, nr)) { close(fd); errno = EROFS; return -1; }
        char *part;
        do { part = strsep(&rest, "/"); } while (part && !*part);
        if (!part) return fd;
        if (!strcmp(part, "..")) { close(fd); errno = EINVAL; return -1; }
        peek = rest;
        while (peek && *peek == '/') peek++;
        int oflags = (!peek || !*peek) ? final_flags : walk_flags;
        int next = openat(fd, part, oflags);
        if (next < 0 && errno == ENOENT && create &&
            (!mkdirat(fd, part, 0700) || errno == EEXIST))
            next = openat(fd, part, oflags);
        int err = errno;
        close(fd);
        errno = err;
        fd = next;
    }
    return -1;
}

static int nvmtl_local_open_dir(NSString *path, char leaf[NAME_MAX + 1]) {
    nvmtl_fspath_buf pb;
    const char *pc = nvmtl_fspath(path, &pb);
    const char *slash = pc ? strrchr(pc, '/') : NULL;
    if (!slash || !slash[1] || strlen(slash + 1) >= NAME_MAX) return -1;
    strlcpy(leaf, slash + 1, NAME_MAX + 1);
    return nvmtl_local_walk(path.stringByDeletingLastPathComponent, NO);
}

static NSData *nvmtl_local_read_raw(NSString *path, size_t maxBytes) {
    char leaf[NAME_MAX + 1];
    int dfd = nvmtl_local_open_dir(path, leaf);
    if (dfd < 0) return nil;
    int fd = openat(dfd, leaf, O_RDONLY | O_CLOEXEC);
    close(dfd);
    if (fd < 0) return nil;
    struct stat sb;
    uint8_t *buf = NULL;
    size_t len = 0, got = 0;
    if (!fstat(fd, &sb) && S_ISREG(sb.st_mode) && sb.st_size >= 0 && (uint64_t)sb.st_size <= maxBytes) {
        len = (size_t)sb.st_size;
        buf = malloc(len ? len : 1);
        while (buf && got < len) {
            ssize_t r = read(fd, buf + got, len - got);
            if (r > 0) got += (size_t)r;
            else if (r < 0 && errno == EINTR) continue;
            else break;
        }
    }
    close(fd);
    if (!buf || got != len) { free(buf); return nil; }
    return [NSData dataWithBytesNoCopy:buf length:len freeWhenDone:YES];
}

// Parse a bounded non-negative LLVM metadata ID (!N), rejecting overflow or out-of-range indices.
static BOOL nvmtl_parse_md_id(const char *digits, const char **after, NSUInteger *outId) {
    if (!digits || digits[0] < '0' || digits[0] > '9') return NO;
    errno = 0;
    char *endp = NULL;
    unsigned long id = strtoul(digits, &endp, 10);
    if (endp == digits || errno == ERANGE || id > 0x7fffffffu) return NO;
    if (after) *after = endp;
    if (outId) *outId = (NSUInteger)id;
    return YES;
}

static BOOL nvmtl_seed_metadata_closed(NSString *tail);

// Accept VCF1-wrapped AIR seeds (verified payload length+hash) or raw LLVM IR whose entire metadata
// tail is closed (every referenced !N node is defined, handling arbitrary depth and cycles) and
// includes a production entry or visible-function metadata list.
static NSString *nvmtl_seed_air_text(NSData *data) {
    if (!data.length) return nil;
    size_t vlen = 0;
    if (nvmtl_cf_check(data.bytes, data.length, &vlen) == NVMTL_CF_OK) {
        if (!vlen || memchr(data.bytes, 0, vlen)) return nil;
        return [[NSString alloc] initWithBytes:data.bytes length:vlen encoding:NSUTF8StringEncoding];
    }
    if (memchr(data.bytes, 0, data.length)) return nil;
    NSString *ir = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (![ir hasSuffix:@"\n"]) return nil;
    NSRange def = [ir rangeOfString:@"define " options:NSBackwardsSearch];
    NSRange end = [ir rangeOfString:@"\n}\n" options:NSBackwardsSearch];
    if (def.location == NSNotFound || end.location == NSNotFound || end.location <= def.location) return nil;
    return nvmtl_seed_metadata_closed([ir substringFromIndex:NSMaxRange(end)]) ? ir : nil;
}

static BOOL nvmtl_seed_metadata_closed(NSString *tail) {
    if (!tail.length) return NO;
    NSMutableIndexSet *defs = [NSMutableIndexSet new], *refs = [NSMutableIndexSet new];
    __block BOOL hasRoot = NO, invalidId = NO;
    [tail enumerateLinesUsingBlock:^(NSString *line, BOOL *stop) {
        if (![line hasPrefix:@"!"]) return;
        const char *s = line.UTF8String;
        if (!s) { invalidId = YES; *stop = YES; return; }
        if (!strncmp(s, "!air.vertex = ", 14) || !strncmp(s, "!air.fragment = ", 16) ||
            !strncmp(s, "!air.kernel = ", 14) || !strncmp(s, "!air.mesh = ", 12) ||
            !strncmp(s, "!air.object = ", 14) || !strncmp(s, "!air.visible = ", 15) ||
            !strncmp(s, "!air.ci = ", 10) || !strncmp(s, "!air.intersection = ", 20))
            hasRoot = YES;
        const char *eq = strchr(s, '=');
        if (!eq) return;
        if (s[1] >= '0' && s[1] <= '9') {
            const char *endp = NULL;
            NSUInteger id = 0;
            if (!nvmtl_parse_md_id(s + 1, &endp, &id) || (*endp != ' ' && *endp != '=')) {
                invalidId = YES; *stop = YES; return;
            }
            [defs addIndex:id];
        }
        BOOL inStr = NO;
        for (const char *p = eq + 1; *p; p++) {
            if (inStr) {
                if (*p == '\\' && p[1]) { p++; continue; }
                if (*p == '"') inStr = NO;
                continue;
            }
            if (*p == ';') break;
            if (*p == '"') { inStr = YES; continue; }
            if (*p != '!') continue;
            if (p[1] < '0' || p[1] > '9') continue;
            const char *endp = NULL;
            NSUInteger id = 0;
            if (!nvmtl_parse_md_id(p + 1, &endp, &id)) { invalidId = YES; *stop = YES; return; }
            [refs addIndex:id];
            p = endp - 1;
        }
    }];
    if (!hasRoot || invalidId) return NO;
    __block BOOL complete = YES;
    [refs enumerateIndexesUsingBlock:^(NSUInteger idx, BOOL *stop) {
        if (![defs containsIndex:idx]) { complete = NO; *stop = YES; }
    }];
    return complete;
}

static _Atomic unsigned long gCacheRefused;
static NSData *nvmtl_local_read(NSString *path) {
    char leaf[NAME_MAX + 1];
    int dfd = nvmtl_local_open_dir(path, leaf);
    if (dfd < 0) return nil;
    size_t n = 0; nvmtl_cf_status st = NVMTL_CF_MISSING;
    uint8_t *b = nvmtl_cf_read_local_at(dfd, leaf, &n, &st);
    close(dfd);
    if (!b) {
        if (st != NVMTL_CF_MISSING) {
            const unsigned long k = atomic_fetch_add(&gCacheRefused, 1) + 1;
            if (!(k & (k - 1))) nvlog("shader cache: refused and removed %s: %s [%lu refused so far]", path.lastPathComponent.UTF8String, nvmtl_cf_why(st), k);
        }
        return nil;
    }
    return [NSData dataWithBytesNoCopy:b length:n freeWhenDone:YES];
}

static NSString *nvmtl_spv_local_path(NSString *name);
static BOOL nvmtl_is_spirv(NSData *d) {
    uint32_t magic = 0;
    if (d.length < 20 || d.length % 4) return NO;
    memcpy(&magic, d.bytes, 4);
    return magic == 0x07230203;
}
// Never follow a local cache link or touch a bound/reserved seed directory.
static void nvmtl_local_touch(NSString *path) {
    char leaf[NAME_MAX + 1];
    int dfd = nvmtl_local_open_dir(path, leaf);
    if (dfd < 0) return;
    struct stat sb;
    if (!fstatat(dfd, leaf, &sb, AT_SYMLINK_NOFOLLOW) && S_ISREG(sb.st_mode) && sb.st_nlink == 1)
        utimensat(dfd, leaf, NULL, AT_SYMLINK_NOFOLLOW);
    close(dfd);
}

static NSData *nvmtl_cache_read(NSString *name) {
    NSData *seed = nvmtl_seed_read(name, YES);
    if (nvmtl_is_spirv(seed)) return seed;
    NSString *path = nvmtl_spv_local_path(name);
    NSData *local = nvmtl_local_read(path);
    if (nvmtl_is_spirv(local)) nvmtl_local_touch(path);
    return local;
}

#include <dirent.h>
static int nvmtl_spvcache_stage_ok(const char *s, size_t n) {
    static const char *const kStages[] = {
        "vertex", "fragment", "kernel", "mesh", "object",
        "fc1", "fcspec5", "refl1", "lk1", "variant1", "samp1", "packfc1"
    };
    for (size_t i = 0; i < sizeof kStages / sizeof kStages[0]; i++)
        if (strlen(kStages[i]) == n && !memcmp(s, kStages[i], n)) return 1;
    return 0;
}

static int nvmtl_spvcache_modes_ok(const char *p, const char *end) {
    static const char *const kModes[] = {
        "-u2", "-p5", "-as1", "-np", "-nf", "-sr", "-st2", "-icbdgc", "-is1"
    };
    size_t idx = 0;
    while (p < end) {
        size_t matched = 0;
        for (; idx < sizeof kModes / sizeof kModes[0]; idx++) {
            size_t len = strlen(kModes[idx]);
            if ((size_t)(end - p) >= len && !memcmp(p, kModes[idx], len)) {
                matched = len;
                idx++;
                break;
            }
        }
        if (!matched) return 0;
        p += matched;
    }
    return 1;
}

static int nvmtl_spvcache_is_entry_name(const char *name) {
    if (!name || strchr(name, '/') || strstr(name, ".tmp") ||
        strspn(name, "0123456789abcdef") != 64 || name[64] != '.') return 0;
    const char *stage = name + 65;
    const char *dot = strchr(stage, '.');
    if (!dot || !nvmtl_spvcache_stage_ok(stage, (size_t)(dot - stage))) return 0;
    const char *tag = dot + 1;
    const char *suffix = strchr(tag, '.');
    if (!suffix || (strcmp(suffix, ".c3.spv") && strcmp(suffix, ".c3.spv.refused"))) return 0;
    const char *modes = NULL;
    if (!strncmp(tag, "sha256-", 7)) {
        if ((size_t)(suffix - tag) < 71 || strspn(tag + 7, "0123456789abcdef") != 64) return 0;
        modes = tag + 71;
    } else if (!strncmp(tag, "private-", 8)) {
        const char *pid = tag + 8;
        size_t pidn = strspn(pid, "0123456789");
        if (!pidn || pidn > 10 || pid[pidn] != '-') return 0;
        const char *ts = pid + pidn + 1;
        size_t tsn = strspn(ts, "0123456789abcdef");
        if (!tsn || tsn > 16) return 0;
        modes = ts + tsn;
    } else return 0;
    return nvmtl_spvcache_modes_ok(modes, suffix);
}

typedef struct { long long use; unsigned long long size; } nvmtl_spvent;
static int nvmtl_spvent_older(const void *a, const void *b) {
    long long x = ((const nvmtl_spvent *)a)->use, y = ((const nvmtl_spvent *)b)->use;
    return (x > y) - (x < y);
}

static DIR *nvmtl_local_scan(const char *dir) {
    int fd = nvmtl_local_walk(@(dir), NO);
    if (fd < 0) return NULL;
    DIR *d = fdopendir(fd);
    if (!d) close(fd);
    return d;
}

static void nvmtl_spvcache_trim_now(const char *dirc) {
    unsigned long long cap = 2048ull * 1024 * 1024;
    const char *e = getenv("NVMTL_SPVCACHE_MAX_MB");
    if (e) { unsigned long long v = strtoull(e, NULL, 10); if (!v) { nvlog("spvcache: trim disabled by NVMTL_SPVCACHE_MAX_MB=0"); return; } cap = v * 1024ull * 1024; }
    unsigned long long pct = 80;
    { const char *t = getenv("NVMTL_SPVCACHE_TARGET_PCT");
      if (t) { unsigned long long v = strtoull(t, NULL, 10); if (v >= 10 && v <= 99) pct = v; } }
    unsigned long long target = cap / 100 * pct;

    DIR *dh = nvmtl_local_scan(dirc);
    if (!dh) { nvlog("spvcache: trim CANNOT READ %s: %s - cache NOT bounded this process", dirc, strerror(errno)); return; }
    int dfd = dirfd(dh);
    if (nvmtl_seed_reserved_fd(dfd)) { closedir(dh); return; }
    size_t room = 4096, n = 0; unsigned long skipped = 0;
    nvmtl_spvent *ents = malloc(room * sizeof *ents);
    unsigned long long total = 0;
    struct dirent *de;
    while ((de = readdir(dh))) {
        if (!nvmtl_spvcache_is_entry_name(de->d_name)) continue;
        struct stat st;
        if (fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) { skipped++; continue; }
        total += (unsigned long long)st.st_size;
        if (!ents) continue;
        if (n == room) {
            nvmtl_spvent *r = realloc(ents, room * 2 * sizeof *ents);
            if (!r) { free(ents); ents = NULL; continue; }
            ents = r; room *= 2;
        }
        ents[n].use = (long long)st.st_mtime; ents[n].size = (unsigned long long)st.st_size; n++;
    }
    if (!ents) { closedir(dh); nvlog("spvcache: trim ABANDONED - out of memory listing %s (%llu MiB counted so far)", dirc, total >> 20); return; }

    if (total <= cap) {
        closedir(dh);
        nvlog("spvcache: %llu.%llu MiB in %lu files (%lu unreadable), under the %llu MiB cap - nothing trimmed",
              total >> 20, ((total & 0xFFFFFull) * 10) >> 20, (unsigned long)n, skipped, cap >> 20);
        free(ents); return;
    }
    qsort(ents, n, sizeof *ents, nvmtl_spvent_older);
    unsigned long long need = total - target;
    unsigned long long slack = need + need / 16;
    unsigned long long acc = 0; long long cutoff = ents[0].use; unsigned long plan = 0;
    for (size_t i = 0; i < n; i++) { acc += ents[i].size; cutoff = ents[i].use; plan = (unsigned long)(i + 1); if (acc >= slack) break; }
    free(ents);

    nvlog("spvcache: %llu.%llu MiB in %lu files (%lu unreadable) over the %llu MiB cap - TRIMMING oldest-use-first to %llu MiB (%llu%%): need %llu.%llu MiB, up to %lu files at last-use <= %lld",
          total >> 20, ((total & 0xFFFFFull) * 10) >> 20, (unsigned long)n, skipped, cap >> 20,
          target >> 20, pct, need >> 20, ((need & 0xFFFFFull) * 10) >> 20, plan, cutoff);

    rewinddir(dh);
    unsigned long long freed = 0; unsigned long gone = 0, failed = 0; int last = 0;
    while ((de = readdir(dh))) {
        if (freed >= need) break;
        if (!nvmtl_spvcache_is_entry_name(de->d_name)) continue;
        struct stat st;
        if (fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) continue;
        if ((long long)st.st_mtime > cutoff) continue;
        if (unlinkat(dfd, de->d_name, 0) == 0) { freed += (unsigned long long)st.st_size; gone++; }
        else { failed++; last = errno; }
    }
    closedir(dh);
    unsigned long long remain = total > freed ? total - freed : 0;
    nvlog("spvcache: trimmed %lu files / %llu.%llu MiB of %llu.%llu MiB needed, %lu unlinks failed (%s); %llu.%llu MiB of the walked set remain against a %llu MiB target%s",
          gone, freed >> 20, ((freed & 0xFFFFFull) * 10) >> 20,
          need >> 20, ((need & 0xFFFFFull) * 10) >> 20,
          failed, failed ? strerror(last) : "none",
          remain >> 20, ((remain & 0xFFFFFull) * 10) >> 20, target >> 20,
          freed >= need ? "" : " - SHORT, TARGET NOT REACHED");
}

#endif
