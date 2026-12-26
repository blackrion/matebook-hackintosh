#include "nvmtl_spvpack.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    spvpack_header_v1 h;
    spvpack_lib_rec_v1 l[2];
    spvpack_entry_rec_v1 e[2];
    unsigned char payload[32];
} fixture;

static void seal(fixture *x) {
    CC_SHA256(x->l, sizeof *x - sizeof x->h, x->h.content_sha256);
}
static int valid(fixture *x) {
    return spvpack_validate_image(x, sizeof *x, "test");
}
#define REJECT(expr) do { fixture bad = x; expr; seal(&bad); assert(!valid(&bad)); } while (0)
int main(int argc, char **argv) {
    fixture x = {.h = {.magic={'S','P','V','P','A','C','K','1'}, .version=1, .file_bytes=sizeof x, .translator_tag="test",
        .lib_count=2, .entry_count=2, .lib_table_off=sizeof x.h, .entry_table_off=sizeof x.h + sizeof x.l,
        .payload_off=sizeof x - sizeof x.payload}};
    memcpy(x.payload, "\x03\x02\x23\x07", 4);
    memcpy(x.payload + 20, "{}[]", 4);
    for (int i = 0; i < 2; ++i) {
        x.l[i].metallib_sha256[0] = (uint8_t)i;
        x.l[i].metallib_len = 100;
        x.l[i].index_off = x.h.payload_off + 20;
        x.l[i].index_len = 2;
        x.e[i].stage_id = (uint8_t)(i + 1);
        x.e[i].entry_flags = SPVPACK_F_COMPLETE | SPVPACK_F_GRID_ONLY_KNOWN | SPVPACK_F_HAS_REFL | SPVPACK_F_HAS_FC_META;
        x.e[i].spv_off = x.h.payload_off; x.e[i].spv_len = 20;
        x.e[i].refl_off = x.h.payload_off + 20; x.e[i].refl_len = 2;
        x.e[i].fc_off = x.h.payload_off + 22; x.e[i].fc_len = 2;
    }
    seal(&x);
    assert(valid(&x));
    assert(spvpack_entry(&x.h, x.e[0].air_sha256, 1) == x.e);
    assert(!spvpack_entry(&x.h, x.e[0].air_sha256, 3));
    assert(spvpack_library(&x.h, x.l[1].metallib_sha256) == x.l + 1);
    for (size_t n = 0; n < sizeof x; ++n) assert(!spvpack_validate_image(&x, n, "test"));
    assert(!spvpack_validate_image(&x, sizeof x, "other"));
    assert(!spvpack_validate_image((char *)&x + 1, sizeof x - 1, "test"));
    REJECT(bad.h.version++);
    REJECT(bad.h.magic[0]++);
    REJECT(bad.h.flags++);
    REJECT(bad.h.entry_table_off = UINT64_MAX);
    REJECT(bad.h.lib_table_off = UINT64_MAX - 7);
    REJECT(bad.h.entry_count = UINT32_MAX);
    REJECT(bad.h.payload_off--);
    REJECT(bad.l[0].index_off = UINT64_MAX);
    REJECT(bad.l[1] = bad.l[0]);
    REJECT(bad.e[0].stage_id = 2);
    REJECT(bad.e[1].stage_id = 7);
    REJECT(bad.e[0].entry_flags |= SPVPACK_F_DEFER_TILE);
    REJECT(bad.e[0].grid_only = 2);
    REJECT(bad.e[0].spv_off++);
    REJECT(bad.e[0].spv_len = 16);
    REJECT(bad.e[0].refl_len = UINT32_MAX);
    REJECT(bad.e[0].fc_off = 1);
    REJECT(bad.payload[0]++);
    x.payload[31]++;
    assert(!valid(&x));
    seal(&x);
    char path[] = "/private/tmp/spvpack-test-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && write(fd, &x, sizeof x) == sizeof x);
    const spvpack_header_v1 *map = spvpack_map(path, 1, "test");
    assert(map && !memcmp(map, &x, sizeof x));
    char tmp_alias[128];
    snprintf(tmp_alias, sizeof tmp_alias, "/tmp/%s", strrchr(path, '/') + 1);
    const spvpack_header_v1 *alias_map = spvpack_map(tmp_alias, 1, "test");
    assert(alias_map && !memcmp(alias_map, &x, sizeof x));
    munmap((void *)alias_map, sizeof x);
    if (geteuid()) assert(!spvpack_map(path, 0, "test"));
    assert(!spvpack_map(path, 1, "other"));
    char link[128];
    snprintf(link, sizeof link, "%s-link", path);
    assert(!symlink(path, link) && !spvpack_map(link, 1, "test"));
    assert(!unlink(link));
    assert(!fchmod(fd, 0664) && !spvpack_map(path, 1, "test"));
    close(fd); unlink(path);
    assert(map->entry_count == 2);
    munmap((void *)map, sizeof x);
    if (argc == 3) {
        map = spvpack_map(argv[1], 1, argv[2]);
        assert(map && map->lib_count && map->entry_count);
        munmap((void *)map, map->file_bytes);
    }
    puts("spvpack: PASS");
    return 0;
}
