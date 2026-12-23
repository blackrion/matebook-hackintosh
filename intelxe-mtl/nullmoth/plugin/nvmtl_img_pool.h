#ifndef NVMTL_IMG_POOL_H
#define NVMTL_IMG_POOL_H
#include <stdint.h>
#include <stdlib.h>

#define NVMTL_IMG_POOL_BLOCK (32u << 20)
#define NVMTL_IMG_POOL_MAX (16u << 20)
#define NVMTL_IMG_POOL_KEEP 2

typedef struct { size_t off, len; } nvmtl_ip_range;
typedef struct {
    size_t size, used;
    uint32_t nlive, nfr, cfr;
    nvmtl_ip_range *fr;
} nvmtl_ip_block;

/* Each coalesced hole precedes a distinct live allocation. Reserve for
   the maximum hole count before taking, so give never needs to allocate. */
static inline int nvmtl_ip_take(nvmtl_ip_block *b, size_t size, size_t align,
                                size_t *out_off, size_t *out_len)
{
    if (!size || size > SIZE_MAX-4095 || (align & (align-1))) return 0;
    if (align < 4096) align = 4096;
    size = (size+4095) & ~(size_t)4095;
    for (uint32_t i = 0; i <= b->nfr; ++i) {
        int bump = i == b->nfr;
        nvmtl_ip_range r = bump ? (nvmtl_ip_range){b->used,b->size-b->used} : b->fr[i];
        size_t at = (r.off+align-1) & ~(align-1);
        if (at < r.off || at-r.off > r.len || r.len-(at-r.off) < size) continue;
        if (b->nlive >= b->cfr) {
            if (b->cfr > UINT32_MAX/2) return 0;
            uint32_t cap = b->cfr ? 2*b->cfr : 8;
            size_t bytes;
            if (__builtin_mul_overflow(cap,sizeof *b->fr,&bytes)) return 0;
            nvmtl_ip_range *p = realloc(b->fr,bytes);
            if (!p) return 0;
            b->fr = p; b->cfr = cap;
        }
        size_t tail = r.off+r.len-(at+size);
        if (bump) b->used = at+size;
        else if (tail) b->fr[i] = (nvmtl_ip_range){at+size,tail};
        else { --b->nfr; b->fr[i] = b->fr[b->nfr]; }
        if (at > r.off) b->fr[b->nfr++] = (nvmtl_ip_range){r.off,at-r.off};
        ++b->nlive;
        *out_off = at; *out_len = size;
        return 1;
    }
    return 0;
}

static inline void nvmtl_ip_give(nvmtl_ip_block *b, size_t off, size_t len)
{
    if (!--b->nlive) { b->used = 0; b->nfr = 0; return; }
    for (uint32_t i = 0; i < b->nfr;) {
        nvmtl_ip_range r = b->fr[i];
        if (r.off+r.len == off) off = r.off;
        else if (off+len != r.off) { ++i; continue; }
        len += r.len;
        --b->nfr; b->fr[i] = b->fr[b->nfr];
        i = 0;
    }
    if (off+len == b->used) b->used = off;
    else b->fr[b->nfr++] = (nvmtl_ip_range){off,len};
}
#endif
