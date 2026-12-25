#ifndef NVMTL_PIPELINE_CACHE_H
#define NVMTL_PIPELINE_CACHE_H
#include "nvmtl_cache_file.h"
#include <CommonCrypto/CommonDigest.h>
#include <stddef.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error NVPC1 and VCF1 require little endian
#endif
#define NVPC_LIMIT (32u << 20)
#ifndef NVMTL_SEED_CACHE_DEFAULT_PATH
#define NVMTL_SEED_CACHE_DEFAULT_PATH "/Library/Application Support/NVMTL/seed.nvpc"
#endif
typedef struct {
    char magic[4];
    uint32_t version, headerBytes, vendor, device, driver;
    uint8_t uuid[16], env[32];
} nvpc_key;
typedef struct {
    nvpc_key key;
    uint64_t bytes;
    uint8_t sha[32];
} nvpc_header;
_Static_assert(sizeof(nvpc_key) == 72 && sizeof(nvpc_header) == 112, "NVPC1 wire layout");
#define NVPC_MAX (NVPC_LIMIT - sizeof(nvpc_header) - NVMTL_CF_FOOTER)

static inline void nvpc_digest(uint8_t out[32], const uint32_t modes[4])
{
    static const char *const names[] = {
        "anv_xe2_force_simd32_cs", "INTEL_DEBUG", "ANV_DEBUG", "INTEL_SIMD_DEBUG", "MESA_SHADER_CACHE_DISABLE",
        "NVMTL_CS_SIMD", "NVMTL_TABLE_SSBO", "NVMTL_NO_PTR_PHI_LOAD", "NVMTL_NO_PIXEL_HW_FILTER"
    };
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    CC_SHA256_Update(&ctx, modes, 4 * sizeof *modes);
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        const char *v = getenv(names[i]);
        CC_SHA256_Update(&ctx, names[i], (CC_LONG)strlen(names[i]) + 1);
        if (v) CC_SHA256_Update(&ctx, v, (CC_LONG)strlen(v) + 1);
        CC_SHA256_Update(&ctx, "\0", 1);
    }
    CC_SHA256_Final(out, &ctx);
}

static inline int nvpc_inner(const nvpc_key *k, const void *data, size_t n)
{
    uint32_t h[4];
    if (n < 32 || n > NVPC_MAX) return 0;
    memcpy(h, data, sizeof h);
    return h[0] == 32 && h[1] == 1 && h[2] == k->vendor &&
           h[3] == k->device && !memcmp((const uint8_t *)data + 16, k->uuid, 16);
}

// The Vulkan payload immediately follows the header in the same allocation.
static inline int nvpc_pack(nvpc_header *h, const nvpc_key *k, size_t n)
{
    if (!nvpc_inner(k, h + 1, n)) return 0;
    h->key = *k;
    h->bytes = n;
    CC_SHA256(h + 1, (CC_LONG)n, h->sha);
    return 1;
}

static inline int nvpc_validate_header(const nvpc_header *h, size_t n, const nvpc_key *k)
{
    if (!h || !k || n < sizeof *h) return 0;
    if (memcmp(&h->key, k, sizeof *k) != 0) return 0;
    if (h->bytes != n - sizeof *h) return 0;
    if (!nvpc_inner(k, h + 1, h->bytes)) return 0;
    uint8_t sha[32];
    return memcmp(CC_SHA256(h + 1, (CC_LONG)h->bytes, sha), h->sha, sizeof sha) == 0;
}

// Both tiers use the bounded, non-following reader. Only a locked local
// directory permits removal, and an I/O or allocation failure is not corruption.
static inline nvpc_header *nvpc_read(int dir, const char *name, const nvpc_key *k,
                                     int root, int clean)
{
    if (!name || !*name || strchr(name, '/')) return NULL;
    size_t n = 0;
    nvmtl_cf_status st;
    nvpc_header *h = (void *)nvmtl_cf_read_at(dir, name, NVPC_LIMIT, root, &n, &st, NVMTL_CF_SEED);
    int invalid = st == NVMTL_CF_HASH || st == NVMTL_CF_LENGTH || st == NVMTL_CF_NO_FOOTER;
    if (h) {
        if (nvpc_validate_header(h, n, k)) return h;
        free(h);
        invalid = 1;
    }
    struct stat sb;
    if (clean && !fstatat(dir, name, &sb, AT_SYMLINK_NOFOLLOW) && S_ISREG(sb.st_mode) &&
        (invalid || sb.st_size < (off_t)NVMTL_CF_FOOTER || sb.st_size > NVPC_LIMIT)) unlinkat(dir, name, 0);
    return NULL;
}

// Read and validate an already-opened read-only seed file descriptor.
// Thread-safe, strictly read-only (zero writes, never unlinks), bounded to NVPC_LIMIT.
static inline nvpc_header *nvpc_read_fd(int fd, const nvpc_key *k, int root)
{
    if (fd < 0 || !k) return NULL;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || !nvmtl_cf_trusted(&sb, NVPC_LIMIT, root)) return NULL;
    size_t len = (size_t)sb.st_size;
    if (len < sizeof(nvpc_header) + 32u + NVMTL_CF_FOOTER) return NULL;
    uint8_t *buf = malloc(len);
    if (!buf) return NULL;
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r > 0) got += (size_t)r;
        else if (r < 0 && errno == EINTR) continue;
        else break;
    }
    size_t payload_len = 0;
    if (got == len && nvmtl_cf_check(buf, len, &payload_len) == NVMTL_CF_OK &&
        nvpc_validate_header((const nvpc_header *)buf, payload_len, k)) {
        return (nvpc_header *)buf;
    }
    free(buf);
    return NULL;
}

// Probe an explicit NVMTL_SEED_CACHE path strictly read-only.
// Supports either a single .nvpc file or a directory containing <hash>.nvpc / seed.nvpc.
// Returns NULL on disabled ("", "0"), missing, untrusted, corrupt, or key-mismatched seeds.
static inline nvpc_header *nvpc_read_seed_override(const char *path, const char *hashname,
                                                   const nvpc_key *k)
{
    if (!path || !path[0] || !strcmp(path, "0") || path[0] != '/' || !k) return NULL;
    errno = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat sb;
    nvpc_header *h = NULL;
    if (fstat(fd, &sb) == 0) {
        if (S_ISREG(sb.st_mode)) {
            h = nvpc_read_fd(fd, k, 0);
        } else if (S_ISDIR(sb.st_mode) && !(sb.st_mode & 0022)) {
            if (hashname && hashname[0]) h = nvpc_read(fd, hashname, k, 0, 0);
            if (!h) h = nvpc_read(fd, "seed.nvpc", k, 0, 0);
        }
    }
    int saved = errno;
    close(fd);
    errno = saved;
    return h;
}
#endif
