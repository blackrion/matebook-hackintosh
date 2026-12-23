#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static int fail_growth;
static void *test_realloc(void *p, size_t n) { return fail_growth ? NULL : realloc(p,n); }
#define realloc test_realloc
#include "nvmtl_img_pool.h"
#undef realloc

int main(void)
{
    const size_t page = 4096;
    nvmtl_ip_block b = { .size = NVMTL_IMG_POOL_BLOCK };
    size_t off, len;
    assert(!nvmtl_ip_take(&b,0,0,&off,&len));
    assert(!nvmtl_ip_take(&b,SIZE_MAX,0,&off,&len));
    assert(!nvmtl_ip_take(&b,1,6144,&off,&len));
    assert(nvmtl_ip_take(&b,1,0,&off,&len) && !off && len == page);
    assert(nvmtl_ip_take(&b,1,16*page,&off,&len) && off == 16*page && b.nfr == 1);
    assert(nvmtl_ip_take(&b,page+1,4*page,&off,&len) && off == 4*page && len == 2*page && b.nfr == 2);
    nvmtl_ip_give(&b,off,len);
    assert(b.nfr == 1 && b.fr[0].off == page && b.fr[0].len == 15*page);
    nvmtl_ip_give(&b,16*page,page);
    assert(!b.nfr && b.used == page);
    nvmtl_ip_give(&b,0,page);
    for (unsigned i = 0; i < 8; i++) assert(nvmtl_ip_take(&b,page,page,&off,&len));
    fail_growth = 1;
    assert(!nvmtl_ip_take(&b,1,16*page,&off,&len) && b.used == 8*page && !b.nfr && b.nlive == 8);
    fail_growth = 0;
    for (unsigned i = 0; i < 8; i++) nvmtl_ip_give(&b,i*page,page);
    nvmtl_ip_range slots[128] = {{0}};
    srand(42);
    for (unsigned k = 0; k < 50000; ++k) {
        unsigned i = rand()%128;
        if (slots[i].len) {
            nvmtl_ip_give(&b,slots[i].off,slots[i].len); slots[i].len = 0;
        } else {
            size_t a = page << (rand()%9), n = 1 + rand()%(1<<20);
            if (!nvmtl_ip_take(&b,n,a,&off,&len)) continue;
            assert(!(off%a) && !(len%page) && len >= n && len-n < page && off+len <= b.size);
            for (unsigned j = 0; j < 128; j++)
                assert(!slots[j].len || slots[j].off >= off+len || slots[j].off+slots[j].len <= off);
            slots[i] = (nvmtl_ip_range){off,len};
        }
        size_t total = 0;
        for (unsigned j = 0; j < 128; ++j) total += slots[j].len;
        for (unsigned j = 0; j < b.nfr; ++j) total += b.fr[j].len;
        assert(total == b.used && b.nfr <= b.nlive);
    }
    for (unsigned i = 0; i < 128; i++) if (slots[i].len) nvmtl_ip_give(&b,slots[i].off,slots[i].len);
    assert(!b.used && !b.nfr && !b.nlive);
    free(b.fr);
    puts("img_pool_test: alignment, split, coalescing, OOM and 50000 random operations passed");
    return 0;
}
