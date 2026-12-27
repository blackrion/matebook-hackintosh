// SPDX-License-Identifier: MIT
#include "isa_cache.h"
#include <CommonCrypto/CommonDigest.h>
#include <limits.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { SLOTS = 8, MAX_ISA = 4*1024*1024 };
// Fixed little-endian 7D55 format. Never serialize pointers, padding or timing.
typedef struct {
    uint32_t magic, abi, pci, size, offset, simd, local[3], push, curbe, scratch,
             grf, threads, mask, ids, order, max_threads, inline_data, buffers,
             shared_bytes, preferred_slm, barrier;
    unsigned char key[32];
} header;
_Static_assert(sizeof(header) == 124, "ISA header layout");
typedef struct {
    header h;
    unsigned char digest[32];
    uint8_t code[];
} record;
struct nm_isa_cache {
    pthread_mutex_t lock;
    char dir[PATH_MAX];
    record *slots[SLOTS];
    unsigned next;
};

nm_isa_cache *nm_isa_open(const char *dir) {
    struct stat st;
    if (!dir || strlen(dir) > PATH_MAX-80 || lstat(dir,&st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0077)) return NULL;
    nm_isa_cache *c = calloc(1,sizeof(*c));
    if (!c || pthread_mutex_init(&c->lock,NULL)) { free(c); return NULL; }
    strcpy(c->dir,dir);
    return c;
}

void nm_isa_close(nm_isa_cache *c) {
    if (!c) return;
    for (unsigned i=0; i<SLOTS; i++) free(c->slots[i]);
    pthread_mutex_destroy(&c->lock);
    free(c);
}

static void checksum(const record *r, unsigned char sum[32]) {
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    CC_SHA256_Update(&ctx,&r->h,sizeof(header));
    CC_SHA256_Update(&ctx,r->code,r->h.size);
    CC_SHA256_Final(sum,&ctx);
}

static record *load(const char *path, const unsigned char key[32], unsigned x) {
    int fd = open(path,O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077)) {
        close(fd);
        return NULL;
    }
    FILE *fp = fdopen(fd,"rb");
    if (!fp) { close(fd); return NULL; }
    header h;
    record *r = NULL;
    if (fread(&h,sizeof(h),1,fp) == 1 && h.magic == 0x4153494e && h.abi == NM_ISA_ABI &&
        h.pci == 0x7d55 && !memcmp(h.key,key,32) && h.size <= MAX_ISA && h.offset < h.size &&
        st.st_size == (off_t)(sizeof(record)+h.size) &&
        h.local[0] == x && h.local[1] == 1 && h.local[2] == 1) {
        r = malloc(sizeof(*r)+h.size);
        if (r) {
            r->h = h;
            unsigned char sum[32];
            bool ok = fread(r->digest,32,1,fp) && fread(r->code,h.size,1,fp) &&
                      fgetc(fp) == EOF && !ferror(fp);
            if (ok) checksum(r,sum);
            if (!ok || memcmp(sum,r->digest,32)) { free(r); r = NULL; }
        }
    }
    fclose(fp);
    return r;
}

static bool publish(const char *path, const record *r) {
    char tmp[PATH_MAX];
    if (snprintf(tmp,sizeof(tmp),"%s.XXXXXX",path) >= (int)sizeof(tmp)) return false;
    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd,"wb");
    if (fp) {
        bool ok = fwrite(r,sizeof(*r)+r->h.size,1,fp) == 1;
        if (!fclose(fp) && ok && !rename(tmp,path)) return true;
    } else close(fd);
    unlink(tmp);
    return false;
}

static record *compile(const nm_specialization *spec, const nm_metallib_fn_t *fn, unsigned x, const unsigned char key[32],
                       char *err, size_t cap) {
    nm_air_module_t m = {0};
    nm_intel_cs_binary_t b = {0};
    if (!nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,cap)) return NULL;
    m.specialization = spec;
    bool ok = m.stage == NM_AIR_STAGE_KERNEL && nm_compile_air_to_intel_cs(&m,x,&b,err,cap);
    nm_air_module_dispose(&m);
    record *r = ok && b.validated && b.binary_size <= MAX_ISA && b.prog_offset < b.binary_size ?
                malloc(sizeof(*r)+b.binary_size) : NULL;
    if (r) {
        r->h = (header){0x4153494e,NM_ISA_ABI,0x7d55,b.binary_size,b.prog_offset,b.simd_size,
            {b.local_size[0],b.local_size[1],b.local_size[2]},b.push_size,b.curbe_read_length,
            b.scratch_bytes,b.grf_count,b.threads_per_tg,b.right_mask,b.generate_local_id,
            b.walk_order,b.max_cs_threads,b.uses_inline_data,b.num_buffers,
            b.shared_bytes,b.preferred_slm,b.uses_barrier,{0}};
        memcpy(r->h.key,key,32);
        memcpy(r->code,b.binary,b.binary_size);
        checksum(r,r->digest);
    }
    nm_intel_cs_binary_dispose(&b);
    return r;
}

bool nm_isa_get_specialized(const nm_specialization *spec, nm_isa_cache *c, const nm_metallib_fn_t *fn, uint32_t x,
                nm_intel_cs_binary_t *out, nm_isa_source *source, char *err, size_t cap) {
    if (err && cap) err[0] = 0;
    if (!c || !out || !source || !fn || fn->stage != NM_AIR_STAGE_KERNEL ||
        !fn->name || !fn->bitcode || !fn->bitcode_size || fn->bitcode_size > UINT32_MAX || !x || x>1024) return false;
    if (spec && !nm_valid_specialization(spec)) return false;
    unsigned char bc[32], key[32];
    CC_SHA256(fn->bitcode,(CC_LONG)fn->bitcode_size,bc);
    uint32_t options[] = {NM_ISA_ABI,0x7d55,x,spec ? (uint32_t)spec->count+1 : 0};
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    CC_SHA256_Update(&ctx,bc,sizeof(bc));
    CC_SHA256_Update(&ctx,options,sizeof(options));
    for (size_t i=0; spec && i<spec->count; i++) {
        const nm_func_const_t *c = spec->entries+i;
        uint32_t words[] = {c->index,c->type};
        CC_SHA256_Update(&ctx,words,sizeof(words));
        CC_SHA256_Update(&ctx,c->bits,nm_fc_width(c->type)*sizeof(uint64_t));
    }
    CC_SHA256_Update(&ctx,fn->name,(CC_LONG)strlen(fn->name));
    CC_SHA256_Final(key,&ctx);

    pthread_mutex_lock(&c->lock);
    record *r = NULL;
    *source = NM_MEMORY;
    for (unsigned i=0; i<SLOTS; i++)
        if (c->slots[i] && !memcmp(c->slots[i]->h.key,key,32)) { r=c->slots[i]; break; }
    if (!r) {
        char path[PATH_MAX];
        int pos = snprintf(path,sizeof(path),"%s/",c->dir);
        for (unsigned i=0; i<32; i++) snprintf(path+pos+2*i,3,"%02x",key[i]);
        *source = NM_DISK;
        r = load(path,key,x);
        if (!r) {
            *source = NM_COMPILED;
            r = compile(spec,fn,x,key,err,cap);
            if (r && !publish(path,r)) {
                if (err && cap) snprintf(err,cap,"ISA publication failed");
                free(r);
                r = NULL;
            }
        }
        if (r) {
            unsigned slot = c->next++ % SLOTS;
            free(c->slots[slot]);
            c->slots[slot] = r;
        }
    }
    bool ok = false;
    if (r) {
        const header *h = &r->h;
        *out = (nm_intel_cs_binary_t){
            .binary=malloc(h->size), .validated=true, .binary_size=h->size,
            .prog_offset=h->offset, .simd_size=h->simd,
            .local_size={h->local[0],h->local[1],h->local[2]},
            .push_size=h->push, .curbe_read_length=h->curbe, .scratch_bytes=h->scratch,
            .grf_count=h->grf, .threads_per_tg=h->threads, .right_mask=h->mask,
            .generate_local_id=h->ids, .walk_order=h->order, .max_cs_threads=h->max_threads,
            .uses_inline_data=h->inline_data, .num_buffers=h->buffers,
            .shared_bytes=h->shared_bytes, .preferred_slm=h->preferred_slm, .uses_barrier=h->barrier,
        };
        ok = out->binary != NULL;
        if (ok) memcpy(out->binary,r->code,h->size);
    }
    pthread_mutex_unlock(&c->lock);
    return ok;
}

bool nm_isa_get(nm_isa_cache *c, const nm_metallib_fn_t *fn, uint32_t x,
                nm_intel_cs_binary_t *out, nm_isa_source *source, char *err, size_t cap) {
    return nm_isa_get_specialized(NULL,c,fn,x,out,source,err,cap);
}
