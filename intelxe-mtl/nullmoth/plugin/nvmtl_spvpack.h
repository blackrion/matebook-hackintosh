#ifndef NVMTL_SPVPACK_H
#define NVMTL_SPVPACK_H
// v1 is little endian, with explicit zero padding to natural 8-byte alignment.
#include <CommonCrypto/CommonDigest.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define SPVPACK_LIMIT (256u << 20)
// Optional table between the entry table and payload. The header bit makes
// old readers reject this extension instead of treating it as padding.
enum { SPVPACK_PROFILE = 1 };
enum { SPVPACK_CODE = 1, SPVPACK_REFLECTION = 2, SPVPACK_FC_INDEX = 3, SPVPACK_LIBKEY = 4 };
enum {
    SPVPACK_F_COMPLETE = 1, SPVPACK_F_DEFER_LINK = 2, SPVPACK_F_DEFER_TILE = 4,
    SPVPACK_F_DEFER_MESH = 8, SPVPACK_F_DEFER_BYVAL = 16,
    SPVPACK_F_GRID_ONLY_KNOWN = 32, SPVPACK_F_HAS_REFL = 64, SPVPACK_F_HAS_FC_META = 128
};
typedef struct {
    char magic[8];
    uint32_t version, flags;
    uint64_t file_bytes;
    uint32_t lib_count, entry_count;
    uint64_t lib_table_off, entry_table_off, payload_off;
    char translator_tag[160];
    uint8_t nvpc_manifest_sha256[32], content_sha256[32];
} spvpack_header_v1;
typedef struct {
    uint8_t metallib_sha256[32];
    uint64_t metallib_len, index_off;
    uint32_t index_len, reserved;
} spvpack_lib_rec_v1;
typedef struct {
    uint8_t air_sha256[32], stage_id, grid_only;
    uint16_t reserved16;
    uint32_t entry_flags, max_workgroup_size, static_tg_bytes;
    uint64_t spv_off;
    uint32_t spv_len, pad0;
    uint64_t refl_off;
    uint32_t refl_len, pad1;
    uint64_t fc_off;
    uint32_t fc_len, pad2;
} spvpack_entry_rec_v1;
typedef struct {
    uint8_t name_sha256[32]; // full cache basename (including stage/modes for c3 files)
    uint64_t off;
    uint32_t len, kind;
} spvpack_cache_rec_v1;
_Static_assert(sizeof(spvpack_header_v1) == 280, "pack header");
_Static_assert(sizeof(spvpack_lib_rec_v1) == 56, "pack library");
_Static_assert(sizeof(spvpack_entry_rec_v1) == 96, "pack entry");
_Static_assert(sizeof(spvpack_cache_rec_v1) == 48, "pack cache record");

static inline const void *spvpack_at(const spvpack_header_v1 *h, uint64_t off) {
    return (const unsigned char *)h + off;
}
static inline int spvpack_slice(const spvpack_header_v1 *h, uint64_t off, uint32_t n) {
    return n ? off >= h->payload_off && off <= h->file_bytes && n <= h->file_bytes - off : off == 0;
}
static inline int spvpack_cmp(const spvpack_entry_rec_v1 *e, const uint8_t *sha, int stage) {
    int c = memcmp(e->air_sha256, sha, 32);
    return c ? c : e->stage_id - stage;
}
static inline uint64_t spvpack_cache_start(const spvpack_header_v1 *h) {
    return h->entry_table_off + (uint64_t)h->entry_count * sizeof(spvpack_entry_rec_v1);
}
static inline int spvpack_code(const spvpack_header_v1 *h, uint64_t off, uint32_t n) {
    return n >= 20 && !((off | n) & 3) && spvpack_slice(h, off, n) &&
           !memcmp(spvpack_at(h, off), "\x03\x02\x23\x07", 4);
}
static inline int spvpack_validate_body(const void *base, size_t len) {
    const spvpack_header_v1 *h = base;
    if (!h || ((uintptr_t)base & 7) || len < sizeof *h || len > SPVPACK_LIMIT ||
        memcmp(h->magic, "SPVPACK1", 8) || h->version != 1 || (h->flags & ~SPVPACK_PROFILE) || h->file_bytes != len ||
        !h->lib_count || !h->entry_count || !h->translator_tag[0] || !memchr(h->translator_tag, 0, sizeof h->translator_tag) ||
        h->lib_table_off < sizeof *h || (h->lib_table_off | h->entry_table_off) & 7 ||
        h->payload_off > len || h->entry_table_off > h->payload_off || h->lib_table_off > h->entry_table_off ||
        h->lib_count > (h->entry_table_off - h->lib_table_off) / sizeof(spvpack_lib_rec_v1) ||
        h->entry_count > (h->payload_off - h->entry_table_off) / sizeof(spvpack_entry_rec_v1)) return 0;
    uint8_t hash[32];
    CC_SHA256(spvpack_at(h, h->lib_table_off), (CC_LONG)(len - h->lib_table_off), hash);
    if (memcmp(hash, h->content_sha256, 32)) return 0;
    const spvpack_lib_rec_v1 *l = spvpack_at(h, h->lib_table_off);
    for (uint32_t i = 0; i < h->lib_count; ++i, ++l)
        if (l->reserved || !l->metallib_len || !l->index_len || !spvpack_slice(h, l->index_off, l->index_len) ||
            (i && memcmp(l[-1].metallib_sha256, l->metallib_sha256, 32) >= 0)) return 0;
    const spvpack_entry_rec_v1 *e = spvpack_at(h, h->entry_table_off);
    for (uint32_t i = 0; i < h->entry_count; ++i, ++e) {
        uint32_t f = e->entry_flags;
        if (!e->stage_id || e->stage_id > 6 || e->grid_only > 1 || e->reserved16 || e->pad0 || e->pad1 || e->pad2 ||
            f > 255 || !!(f & SPVPACK_F_HAS_REFL) != !!e->refl_len || !!(f & SPVPACK_F_HAS_FC_META) != !!e->fc_len ||
            ((f & SPVPACK_F_COMPLETE) && (e->stage_id > 3 || (f & 30) || !e->spv_len || !e->refl_len || !(f & SPVPACK_F_GRID_ONLY_KNOWN))) ||
            (i && spvpack_cmp(e - 1, e->air_sha256, e->stage_id) >= 0) ||
            !spvpack_slice(h, e->spv_off, e->spv_len) || !spvpack_slice(h, e->refl_off, e->refl_len) ||
            !spvpack_slice(h, e->fc_off, e->fc_len) || (e->spv_len && !spvpack_code(h, e->spv_off, e->spv_len))) return 0;
    }
    if (h->flags & SPVPACK_PROFILE) {
        uint64_t start = spvpack_cache_start(h), bytes = h->payload_off - start;
        const spvpack_cache_rec_v1 *r = spvpack_at(h, start);
        if (!bytes || bytes % sizeof *r) return 0;
        uint64_t end = h->payload_off;
        for (uint64_t i = 0; i < bytes / sizeof *r; ++i, ++r) {
            if ((i && memcmp(r[-1].name_sha256, r->name_sha256, 32) >= 0) ||
                !r->len || r->len > (32u << 20) || r->off < end || (r->off & 3) || !spvpack_slice(h, r->off, r->len) ||
                r->kind < SPVPACK_CODE || r->kind > SPVPACK_LIBKEY ||
                (r->kind == SPVPACK_CODE && !spvpack_code(h, r->off, r->len)) ||
                (r->kind == SPVPACK_FC_INDEX && r->len > 1024) ||
                (r->kind == SPVPACK_LIBKEY && (r->len != 128 || memcmp(spvpack_at(h, r->off), "NVLK1\0\0\0", 8)))) return 0;
            end = r->off + r->len;
        }
    }
    return 1;
}
static inline int spvpack_matches(const spvpack_header_v1 *h, const char *tag) {
    return tag && *tag && !strcmp(h->translator_tag, tag);
}
static inline int spvpack_validate_image(const void *base, size_t len, const char *expected_tag) {
    return spvpack_validate_body(base, len) && spvpack_matches(base, expected_tag);
}
// Only for a validated map. The file is immutable for the process lifetime.
static inline const spvpack_cache_rec_v1 *spvpack_cached(const spvpack_header_v1 *h, const char *name, uint32_t kind) {
    if (!h || !(h->flags & SPVPACK_PROFILE) || !name || !*name) return NULL;
    size_t len = strlen(name);
    if (len > 255) return NULL;
    uint8_t key[32];
    CC_SHA256(name, (CC_LONG)len, key);
    uint64_t start = spvpack_cache_start(h);
    const spvpack_cache_rec_v1 *a = spvpack_at(h, start);
    size_t lo = 0, hi = (h->payload_off - start) / sizeof *a;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        int c = memcmp(a[m].name_sha256, key, 32);
        if (!c) return a[m].kind == kind ? a + m : NULL;
        if (c < 0) lo = m + 1; else hi = m;
    }
    return NULL;
}
static inline const spvpack_lib_rec_v1 *spvpack_library(const spvpack_header_v1 *h, const uint8_t *sha) {
    const spvpack_lib_rec_v1 *a = spvpack_at(h, h->lib_table_off);
    uint32_t lo = 0, hi = h->lib_count;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        int c = memcmp(a[m].metallib_sha256, sha, 32);
        if (!c) return a + m;
        if (c < 0) lo = m + 1; else hi = m;
    }
    return NULL;
}
static inline const spvpack_entry_rec_v1 *spvpack_entry(const spvpack_header_v1 *h, const uint8_t *sha, int stage) {
    const spvpack_entry_rec_v1 *a = spvpack_at(h, h->entry_table_off);
    uint32_t lo = 0, hi = h->entry_count;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        int c = spvpack_cmp(a + m, sha, stage);
        if (!c) return a + m;
        if (c < 0) lo = m + 1; else hi = m;
    }
    return NULL;
}
// Pin each directory before opening the next component. Never follow a symlink,
// except canonicalizing macOS root aliases /tmp -> /private/tmp and /var -> /private/var.
static inline const spvpack_header_v1 *spvpack_map_for_tag(const char *path, int user, const char *tag,
                                                          const char *(*resolve_tag)(void)) {
    if (!path || *path != '/') return NULL;
    char canon[1024];
    if (!strncmp(path, "/tmp/", 5) || !strncmp(path, "/var/", 5)) {
        int n = snprintf(canon, sizeof canon, "/private%s", path);
        if (n <= 0 || (size_t)n >= sizeof canon) return NULL;
        path = canon;
    }
    const int dir_flags = O_SEARCH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    const int file_flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = open("/", dir_flags);
    while (fd >= 0) {
        if (!user) {
            struct stat dsb;
            if (fstat(fd, &dsb) || !S_ISDIR(dsb.st_mode) || dsb.st_uid != 0 || (dsb.st_mode & 0022)) {
                close(fd);
                return NULL;
            }
        }
        while (*path == '/') ++path;
        if (!*path) { close(fd); return NULL; }
        const char *start = path;
        path += strcspn(path, "/");
        size_t n = (size_t)(path - start);
        const char *tail = path;
        while (*tail == '/') ++tail;
        char part[256];
        if (!n || n >= sizeof part || (n == 1 && *start == '.') || (n == 2 && !memcmp(start, "..", 2))) { close(fd); return NULL; }
        memcpy(part, start, n); part[n] = 0;
        int next = openat(fd, part, *tail ? dir_flags : file_flags);
        close(fd); fd = next;
        if (!*tail) break;
        path = tail - 1;
    }
    if (fd < 0) return NULL;
    struct stat s;
    void *p = MAP_FAILED;
    if (!fstat(fd, &s) && S_ISREG(s.st_mode) && !(s.st_mode & 0022) &&
        (!s.st_uid || (user && s.st_uid == geteuid())) && s.st_size > 0 && s.st_size <= SPVPACK_LIMIT)
        p = mmap(NULL, (size_t)s.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    // Pipeline-cache prefetch can hash the translator in parallel with the
    // archive. Do not publish any mapped bytes until both checks succeed.
    if (spvpack_validate_body(p, (size_t)s.st_size) && spvpack_matches(p, resolve_tag ? resolve_tag() : tag)) return p;
    munmap(p, (size_t)s.st_size);
    return NULL;
}
static inline const spvpack_header_v1 *spvpack_map(const char *path, int user, const char *tag) {
    return spvpack_map_for_tag(path, user, tag, NULL);
}
#endif
