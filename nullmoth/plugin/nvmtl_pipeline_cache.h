#ifndef NVMTL_PIPELINE_CACHE_H
#define NVMTL_PIPELINE_CACHE_H
#include "nvmtl_cache_file.h"
#include <CommonCrypto/CommonDigest.h>
#include <stddef.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error NVPC1 and VCF1 require little endian
#endif
#define NVPC_LIMIT (32u << 20)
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
        uint8_t sha[32];
        if (n >= sizeof *h && !memcmp(&h->key, k, sizeof *k) &&
            h->bytes == n - sizeof *h && nvpc_inner(k, h + 1, h->bytes) &&
            !memcmp(CC_SHA256(h + 1, (CC_LONG)h->bytes, sha), h->sha, sizeof sha)) return h;
        free(h);
        invalid = 1;
    }
    struct stat sb;
    if (clean && !fstatat(dir, name, &sb, AT_SYMLINK_NOFOLLOW) && S_ISREG(sb.st_mode) &&
        (invalid || sb.st_size < (off_t)NVMTL_CF_FOOTER || sb.st_size > NVPC_LIMIT)) unlinkat(dir, name, 0);
    return NULL;
}
#endif
