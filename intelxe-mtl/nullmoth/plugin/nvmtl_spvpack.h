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
_Static_assert(sizeof(spvpack_header_v1) == 280, "pack header");
_Static_assert(sizeof(spvpack_lib_rec_v1) == 56, "pack library");
_Static_assert(sizeof(spvpack_entry_rec_v1) == 96, "pack entry");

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
static inline int spvpack_validate_image(const void *base, size_t len, const char *expected_tag) {
    const spvpack_header_v1 *h = base;
    if (!h || !expected_tag || !*expected_tag || ((uintptr_t)base & 7) || len < sizeof *h || len > SPVPACK_LIMIT ||
        memcmp(h->magic, "SPVPACK1", 8) || h->version != 1 || h->flags || h->file_bytes != len ||
        !memchr(h->translator_tag, 0, sizeof h->translator_tag) || strcmp(h->translator_tag, expected_tag) ||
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
            !spvpack_slice(h, e->fc_off, e->fc_len) || (e->spv_len && (e->spv_len < 20 ||
            ((e->spv_off | e->spv_len) & 3) || memcmp(spvpack_at(h, e->spv_off), "\x03\x02\x23\x07", 4)))) return 0;
    }
    return 1;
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
static inline const spvpack_header_v1 *spvpack_map(const char *path, int user, const char *tag) {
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
    if (spvpack_validate_image(p, (size_t)s.st_size, tag)) return p;
    munmap(p, (size_t)s.st_size);
    return NULL;
}
#endif
