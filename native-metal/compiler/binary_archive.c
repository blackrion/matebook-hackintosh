// SPDX-License-Identifier: MIT
#include "binary_archive.h"
#include "isa_cache.h"
#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error Xe archive requires a little-endian host
#endif
enum { MAX_FILE=64*1024*1024, MAX_PART=8*1024*1024 };
static const uint32_t format[]={0x41424d4e,1,0x80867d55,1270,NM_ISA_ABI};
typedef struct {
    uint8_t key[32];
    uint32_t kind, meta, code, fs;
    uint8_t digest[32];
} record;
_Static_assert(sizeof(record)==80,"archive layout");

bool nm_pipeline_key(nm_pipeline *p, const void *library, size_t size,
                     const char *entry, const char *fragment, uint32_t options,
                     const nm_specialization *spec) {
    if (!p || !library || !size || size>UINT32_MAX || !entry || !*entry ||
        (fragment && !*fragment) || (spec && !nm_valid_specialization(spec))) return false;
    p->kind=fragment ? NM_RENDER : NM_COMPUTE;
    uint32_t fields[]={p->kind,options,(uint32_t)size,spec ? (uint32_t)spec->count+1 : 0};
    CC_SHA256_CTX h;
    CC_SHA256_Init(&h);
    CC_SHA256_Update(&h,format,sizeof(format));
    CC_SHA256_Update(&h,fields,sizeof(fields));
    CC_SHA256_Update(&h,library,(CC_LONG)size);
    CC_SHA256_Update(&h,entry,(CC_LONG)strlen(entry)+1);
    if (fragment) CC_SHA256_Update(&h,fragment,(CC_LONG)strlen(fragment)+1);
    for (size_t i=0; spec && i<spec->count; i++) {
        const nm_func_const_t *c=spec->entries+i;
        uint32_t tag[]={c->index,c->type};
        CC_SHA256_Update(&h,tag,sizeof(tag));
        CC_SHA256_Update(&h,c->bits,8*nm_fc_width(c->type));
    }
    CC_SHA256_Final(p->key,&h);
    return true;
}

static size_t extent(record r) {
    if (!r.meta || !r.code || r.meta>MAX_PART || r.code>MAX_PART || r.fs>MAX_PART ||
        (r.kind!=NM_RENDER && r.kind!=NM_COMPUTE) || (r.kind==NM_RENDER)!=!!r.fs) return 0;
    return r.meta+r.code+r.fs;
}

static void checksum(const record *r, const nm_pipeline *p, uint8_t out[32]) {
    CC_SHA256_CTX h;
    CC_SHA256_Init(&h);
    CC_SHA256_Update(&h,format,sizeof(format));
    CC_SHA256_Update(&h,r,offsetof(record,digest));
    CC_SHA256_Update(&h,p->metadata,r->meta);
    CC_SHA256_Update(&h,p->isa,r->code);
    if (r->fs) CC_SHA256_Update(&h,p->fragment,r->fs);
    CC_SHA256_Final(out,&h);
}

static int by_key(const void *a,const void *b) {
    return memcmp(((const nm_pipeline *)a)->key,((const nm_pipeline *)b)->key,32);
}

bool nm_archive_write(const char *path,const nm_pipeline *entries,unsigned count) {
    if (!path || !entries || !count || count>NM_ARCHIVE_LIMIT) return false;
    nm_pipeline sorted[NM_ARCHIVE_LIMIT];
    memcpy(sorted,entries,count*sizeof(*entries));
    qsort(sorted,count,sizeof(*entries),by_key);
    char *tmp=NULL;
    if (asprintf(&tmp,"%s.XXXXXX",path)<0) return false;
    int fd=mkstemp(tmp);
    FILE *f=fd<0 ? NULL : fdopen(fd,"wb");
    uint32_t n=count;
    bool ok=f && fwrite(format,sizeof(format),1,f) && fwrite(&n,4,1,f);
    size_t total=sizeof(format)+4;
    for (unsigned i=0; ok && i<count; i++) {
        nm_pipeline *p=sorted+i;
        record r={.kind=p->kind,.meta=p->metadata_size,.code=p->isa_size,.fs=p->fragment_size};
        memcpy(r.key,p->key,32);
        total+=sizeof(r)+extent(r);
        if (!extent(r) || total>MAX_FILE || !p->metadata || !p->isa || (r.fs && !p->fragment) ||
            (i && !by_key(p-1,p))) { ok=false; break; }
        checksum(&r,p,r.digest);
        ok=fwrite(&r,sizeof(r),1,f) && fwrite(p->metadata,r.meta,1,f) &&
            fwrite(p->isa,r.code,1,f) && (!r.fs || fwrite(p->fragment,r.fs,1,f));
    }
    if (f) ok=!fclose(f) && ok;
    else if (fd>=0) close(fd);
    if (ok) ok=!rename(tmp,path);
    if (!ok && fd>=0) unlink(tmp);
    free(tmp);
    return ok;
}

void nm_archive_close(nm_archive *a) {
    free(a->storage);
    *a=(nm_archive){0};
}

bool nm_archive_read(const char *path,nm_archive *out) {
    if (!path || !out) return false;
    FILE *f=fopen(path,"rb");
    if (!f) return false;
    long len=fseek(f,0,SEEK_END) ? -1 : ftell(f);
    if (fseek(f,0,SEEK_SET)) { fclose(f); return false; }
    nm_archive a={0};
    if (len>=(long)sizeof(format)+4 && len<=MAX_FILE) a.storage=malloc(len);
    bool ok=a.storage && fread(a.storage,len,1,f) && fgetc(f)==EOF && !ferror(f);
    fclose(f);
    if (!ok || memcmp(a.storage,format,sizeof(format))) goto fail;
    uint8_t *cur=a.storage+sizeof(format), *end=a.storage+len;
    memcpy(&a.count,cur,4);
    cur+=4;
    if (!a.count || a.count>NM_ARCHIVE_LIMIT) goto fail;
    for (unsigned i=0;i<a.count;i++) {
        record r;
        if ((size_t)(end-cur)<sizeof(r)) goto fail;
        memcpy(&r,cur,sizeof(r));
        cur+=sizeof(r);
        if (!extent(r) || extent(r)>(size_t)(end-cur)) goto fail;
        nm_pipeline *p=a.entries+i;
        *p=(nm_pipeline){.kind=r.kind,.metadata_size=r.meta,.isa_size=r.code,.fragment_size=r.fs,
                         .metadata=cur,.isa=cur+r.meta,.fragment=r.fs ? cur+r.meta+r.code : NULL};
        memcpy(p->key,r.key,32);
        uint8_t hash[32];
        checksum(&r,p,hash);
        if (memcmp(hash,r.digest,32) || (i && by_key(p-1,p)>=0)) goto fail;
        cur+=extent(r);
    }
    if (cur!=end) goto fail;
    *out=a;
    return true;
fail:
    nm_archive_close(&a);
    return false;
}

const nm_pipeline *nm_archive_find(const nm_archive *a,const uint8_t key[32]) {
    for (unsigned i=0;i<a->count;i++)
        if (!memcmp(key,a->entries[i].key,32)) return a->entries+i;
    return NULL;
}
