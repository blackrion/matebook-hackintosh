/*
 * seed_nvpc_unit.c - Host unit tests for read-only prewarmed seed.nvpc cache.
 *
 * Build & run with ASAN+UBSan:
 *   clang -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
 *     -pthread -Iintelxe-mtl/nullmoth/plugin intelxe-mtl/user/tests/plugin/seed_nvpc_unit.c \
 *     -o /tmp/seed_nvpc_unit && /tmp/seed_nvpc_unit
 */
#ifdef NDEBUG
#error "seed_nvpc_unit requires assertions"
#endif

#include "nvmtl_pipeline_cache.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    nvpc_header header;
    uint32_t words[16];
} test_nvpc_image;

static void init_key(nvpc_key *k, uint32_t device_id)
{
    memset(k, 0, sizeof *k);
    memcpy(k->magic, "NVPC", 4);
    k->version = 1;
    k->headerBytes = sizeof(nvpc_header);
    k->vendor = 0x8086;
    k->device = device_id;
    k->driver = 0x06863063;
    for (unsigned i = 0; i < 16; ++i) k->uuid[i] = (uint8_t)(0xA0 + i);
    for (unsigned i = 0; i < 32; ++i) k->env[i] = (uint8_t)(0x10 + i);
}

static void init_image(test_nvpc_image *img, const nvpc_key *k, uint32_t marker)
{
    memset(img, 0, sizeof *img);
    img->words[0] = 32; /* VkPipelineCacheHeaderVersionOne.headerSize */
    img->words[1] = 1;  /* VK_PIPELINE_CACHE_HEADER_VERSION_ONE */
    img->words[2] = k->vendor;
    img->words[3] = k->device;
    memcpy(img->words + 4, k->uuid, 16);
    img->words[8] = marker;
    img->words[9] = 0xCAFEBABEu ^ marker;
    assert(nvpc_pack(&img->header, k, sizeof img->words));
}

static void write_nvpc_file(const char *path, const test_nvpc_image *img)
{
    assert(nvmtl_cf_write(path, img, sizeof *img) == 0);
}

typedef struct {
    const char *path;
    const nvpc_key *key;
    uint32_t expected_marker;
    int iterations;
} thread_ctx;

static void *reader_thread(void *arg)
{
    const thread_ctx *ctx = (const thread_ctx *)arg;
    for (int i = 0; i < ctx->iterations; ++i) {
        nvpc_header *h = nvpc_read_seed_override(ctx->path, NULL, ctx->key);
        assert(h != NULL);
        assert(h->bytes == sizeof(((test_nvpc_image *)0)->words));
        const uint32_t *w = (const uint32_t *)(h + 1);
        assert(w[8] == ctx->expected_marker);
        assert(w[9] == (0xCAFEBABEu ^ ctx->expected_marker));
        free(h);
    }
    return NULL;
}

int main(void)
{
    char tmp[PATH_MAX];
    assert(snprintf(tmp, sizeof tmp, "%s/nvpc-seed-unit.XXXXXX", getenv("TMPDIR") ?: "/tmp") < (int)sizeof tmp);
    assert(mkdtemp(tmp) != NULL);

    nvpc_key mtl_key, bmg_key;
    init_key(&mtl_key, 0x7D55); /* Meteor Lake */
    init_key(&bmg_key, 0xE20B); /* Battlemage */

    char seed_path[PATH_MAX];
    char missing_path[PATH_MAX];
    char symlink_path[PATH_MAX];
    char seed_dir[PATH_MAX];
    char local_dir[PATH_MAX];
    snprintf(seed_path, sizeof seed_path, "%s/seed.nvpc", tmp);
    snprintf(missing_path, sizeof missing_path, "%s/does-not-exist.nvpc", tmp);
    snprintf(symlink_path, sizeof symlink_path, "%s/link.nvpc", tmp);
    snprintf(seed_dir, sizeof seed_dir, "%s/seeddir", tmp);
    snprintf(local_dir, sizeof local_dir, "%s/localdir", tmp);
    assert(mkdir(seed_dir, 0755) == 0);
    assert(mkdir(local_dir, 0700) == 0);

    /* 1. Missing & disabled overrides */
    assert(nvpc_read_seed_override(NULL, NULL, &mtl_key) == NULL);
    assert(nvpc_read_seed_override("", NULL, &mtl_key) == NULL);
    assert(nvpc_read_seed_override("0", NULL, &mtl_key) == NULL);
    assert(nvpc_read_seed_override("relative/seed.nvpc", NULL, &mtl_key) == NULL);
    assert(nvpc_read_seed_override(missing_path, NULL, &mtl_key) == NULL);

    /* 2. Valid read-only hit + zero writes verification (0444 read-only file) */
    test_nvpc_image mtl_img;
    init_image(&mtl_img, &mtl_key, 0x11112222u);
    write_nvpc_file(seed_path, &mtl_img);
    assert(chmod(seed_path, 0444) == 0);

    struct stat before_sb, after_sb;
    assert(stat(seed_path, &before_sb) == 0);
    /* A default-directory probe left EPERM, but the explicit file is readable. */
    assert(!setenv("NVMTL_SEED_CACHE", seed_path, 1));
    errno = EPERM;
    nvpc_header *hit = nvpc_read_seed_override(getenv("NVMTL_SEED_CACHE"), NULL, &mtl_key);
    unsetenv("NVMTL_SEED_CACHE");
    assert(hit != NULL);
    assert(hit->bytes == sizeof mtl_img.words);
    assert(((const uint32_t *)(hit + 1))[8] == 0x11112222u);
    free(hit);
    assert(stat(seed_path, &after_sb) == 0);
    assert(before_sb.st_size == after_sb.st_size && before_sb.st_mtime == after_sb.st_mtime);

    /* 3. Cross-GPU (BMG vs MTL), version, driver, UUID, and env mismatch must be rejected */
    assert(nvpc_read_seed_override(seed_path, NULL, &bmg_key) == NULL);

    nvpc_key bad_ver = mtl_key;
    bad_ver.version = 2;
    assert(nvpc_read_seed_override(seed_path, NULL, &bad_ver) == NULL);

    nvpc_key bad_drv = mtl_key;
    bad_drv.driver ^= 1;
    assert(nvpc_read_seed_override(seed_path, NULL, &bad_drv) == NULL);

    nvpc_key bad_uuid = mtl_key;
    bad_uuid.uuid[0] ^= 0xFF;
    assert(nvpc_read_seed_override(seed_path, NULL, &bad_uuid) == NULL);

    nvpc_key bad_env = mtl_key;
    bad_env.env[31] ^= 0x01;
    assert(nvpc_read_seed_override(seed_path, NULL, &bad_env) == NULL);

    /* 4. Symlink, world-writable, and corrupt files refused WITHOUT deleting seed */
    assert(symlink(seed_path, symlink_path) == 0);
    assert(nvpc_read_seed_override(symlink_path, NULL, &mtl_key) == NULL);
    assert(unlink(symlink_path) == 0);

    assert(chmod(seed_path, 0666) == 0);
    assert(nvpc_read_seed_override(seed_path, NULL, &mtl_key) == NULL);
    assert(chmod(seed_path, 0644) == 0);

    /* Corrupt payload byte -> VCF1 hash mismatch, seed stays intact on disk */
    int fd = open(seed_path, O_RDWR);
    assert(fd >= 0 && pwrite(fd, "\xFF", 1, sizeof(nvpc_header) + 32) == 1);
    close(fd);
    assert(nvpc_read_seed_override(seed_path, NULL, &mtl_key) == NULL);
    assert(access(seed_path, F_OK) == 0);

    /* Corrupt inner SHA-256 (with valid VCF1 footer) -> rejected, seed stays intact */
    test_nvpc_image bad_sha = mtl_img;
    bad_sha.header.sha[0] ^= 0x80;
    write_nvpc_file(seed_path, &bad_sha);
    assert(nvpc_read_seed_override(seed_path, NULL, &mtl_key) == NULL);
    assert(access(seed_path, F_OK) == 0);

    /* Truncated file -> rejected, seed stays intact */
    assert(truncate(seed_path, 10) == 0);
    assert(nvpc_read_seed_override(seed_path, NULL, &mtl_key) == NULL);
    assert(access(seed_path, F_OK) == 0);

    /* Restore valid read-only seed */
    write_nvpc_file(seed_path, &mtl_img);
    assert(chmod(seed_path, 0444) == 0);

    /* 5. Directory override: <hash>.nvpc preferred, falls back to seed.nvpc */
    char dir_seed[PATH_MAX], dir_hash[PATH_MAX];
    const char *hash_name = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef.nvpc";
    snprintf(dir_seed, sizeof dir_seed, "%s/seed.nvpc", seed_dir);
    snprintf(dir_hash, sizeof dir_hash, "%s/%s", seed_dir, hash_name);
    write_nvpc_file(dir_seed, &mtl_img);
    hit = nvpc_read_seed_override(seed_dir, hash_name, &mtl_key);
    assert(hit != NULL && ((const uint32_t *)(hit + 1))[8] == 0x11112222u);
    free(hit);

    test_nvpc_image hash_img;
    init_image(&hash_img, &mtl_key, 0x33334444u);
    write_nvpc_file(dir_hash, &hash_img);
    hit = nvpc_read_seed_override(seed_dir, hash_name, &mtl_key);
    assert(hit != NULL && ((const uint32_t *)(hit + 1))[8] == 0x33334444u);
    free(hit);

    /* Group/world-writable seed directory must be rejected */
    assert(chmod(seed_dir, 0775) == 0);
    assert(nvpc_read_seed_override(seed_dir, hash_name, &mtl_key) == NULL);
    assert(chmod(seed_dir, 0755) == 0);

    /* 6. Writable local cache priority over seed */
    int lfd = open(local_dir, O_RDONLY | O_DIRECTORY);
    assert(lfd >= 0);
    test_nvpc_image local_img;
    init_image(&local_img, &mtl_key, 0x55556666u);
    assert(nvmtl_cf_write_at(lfd, "app.nvpc", &local_img, sizeof local_img) == 0);
    nvpc_header *local_h = nvpc_read(lfd, "app.nvpc", &mtl_key, 0, 1);
    nvpc_header *seed_h = nvpc_read_seed_override(seed_path, NULL, &mtl_key);
    assert(local_h != NULL && seed_h != NULL);
    nvpc_header *primary = local_h ? local_h : seed_h;
    assert(((const uint32_t *)(primary + 1))[8] == 0x55556666u);
    free(local_h);
    free(seed_h);
    close(lfd);

    /* 7. Thread-safety stress test: 16 concurrent readers x 64 iterations */
    enum { NTHREADS = 16 };
    pthread_t threads[NTHREADS];
    thread_ctx ctx = { .path = seed_path, .key = &mtl_key, .expected_marker = 0x11112222u, .iterations = 64 };
    for (int i = 0; i < NTHREADS; ++i)
        assert(pthread_create(&threads[i], NULL, reader_thread, &ctx) == 0);
    for (int i = 0; i < NTHREADS; ++i)
        assert(pthread_join(threads[i], NULL) == 0);

    /* Cleanup */
    assert(chmod(seed_path, 0644) == 0);
    unlink(seed_path);
    unlink(dir_seed);
    unlink(dir_hash);
    char local_app[PATH_MAX];
    snprintf(local_app, sizeof local_app, "%s/app.nvpc", local_dir);
    unlink(local_app);
    rmdir(seed_dir);
    rmdir(local_dir);
    rmdir(tmp);

    puts("seed_nvpc_unit: ALL PASSED");
    return 0;
}
