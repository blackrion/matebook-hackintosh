// SPDX-License-Identifier: MIT
#include "../compiler/isa_cache.h"
#include "../air/direct.h"
#include "image_audit.h"
#include <dirent.h>
#include <CommonCrypto/CommonDigest.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(1); } } while (0)

static double ms(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1e6;
}

static nm_isa_source fetch(nm_isa_cache *c, const nm_metallib_fn_t *fn,
                           const nm_intel_cs_binary_t *ref) {
    nm_intel_cs_binary_t b = {0};
    char err[256];
    nm_isa_source source;
    CHECK(nm_isa_get(c,fn,ref->local_size[0],&b,&source,err,sizeof(err)));
    CHECK(b.validated && b.binary_size == ref->binary_size && b.prog_offset == ref->prog_offset &&
          b.simd_size == ref->simd_size && b.right_mask == ref->right_mask &&
          b.threads_per_tg == ref->threads_per_tg && b.local_size[0] == ref->local_size[0] &&
          b.shared_bytes == ref->shared_bytes && b.uses_barrier == ref->uses_barrier &&
          b.preferred_slm == ref->preferred_slm &&
          b.num_buffers == ref->num_buffers && !memcmp(b.binary,ref->binary,b.binary_size));
    b.binary[0] ^= 1; // callers must not alias the memory cache
    nm_intel_cs_binary_dispose(&b);
    return source;
}

static nm_isa_source reopen(const char *dir, const nm_metallib_fn_t *fn,
                            const nm_intel_cs_binary_t *ref) {
    nm_isa_cache *c = nm_isa_open(dir);
    CHECK(c);
    nm_isa_source s = fetch(c,fn,ref);
    nm_isa_close(c);
    return s;
}

static void only_file(const char *dir, char path[1024]) {
    DIR *d = opendir(dir);
    CHECK(d);
    struct dirent *e;
    unsigned count = 0;
    while ((e=readdir(d))) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        CHECK(strlen(e->d_name)==64 && snprintf(path,1024,"%s/%s",dir,e->d_name)<1024);
        count++;
    }
    closedir(d);
    CHECK(count==1);
}

static void file_digest(const char *path, unsigned char hash[32]) {
    FILE *fp = fopen(path,"rb");
    uint8_t data[8192];
    CHECK(fp);
    size_t size = fread(data,1,sizeof(data),fp);
    CHECK(size && feof(fp) && !ferror(fp));
    fclose(fp);
    CC_SHA256(data,(CC_LONG)size,hash);
}

int main(int argc, char **argv) {
    CHECK(argc==3 || argc==4);
    const char *dir = argv[1];
    FILE *fp = fopen(argv[2],"rb");
    CHECK(fp && !fseek(fp,0,SEEK_END));
    long size = ftell(fp);
    rewind(fp);
    uint8_t *data = malloc(size);
    CHECK(data && fread(data,size,1,fp)==1);
    fclose(fp);
    nm_metallib_t lib = {0};
    CHECK(direct(data,size,&lib));
    const nm_metallib_fn_t *fn = nm_metallib_find(&lib,argc==4 ? "slm_reduce" : "convert_rgb8_to_rgba8_buffer");
    nm_air_module_t m = {0};
    nm_intel_cs_binary_t ref = {0}, other = {0};
    char err[256];
    alarm(5);
    CHECK(fn && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,fn->name,&m,err,sizeof(err)));
    double start = ms();
    CHECK(nm_compile_air_to_intel_cs(&m,argc==4 ? 64 : 32,&ref,err,sizeof(err)));
    double cold = ms()-start;
    nm_air_module_dispose(&m);
    nm_isa_cache *c = nm_isa_open(dir);
    CHECK(c && fetch(c,fn,&ref)==NM_COMPILED);
    if (argc==4) {
        CHECK(!strcmp(argv[3],"--slm") && ref.shared_bytes==256 && ref.uses_barrier && ref.preferred_slm);
        CHECK(fetch(c,fn,&ref)==NM_MEMORY);
        nm_isa_close(c);
        CHECK(reopen(dir,fn,&ref)==NM_DISK);
        nm_intel_cs_binary_dispose(&ref);
        nm_metallib_dispose(&lib);
        free(data);
        puts("SLM and barrier metadata preserved in memory and on disk");
        return !audit_passed(audit_loaded_images());
    }
    enum { N=2000, D=200 };
    start = ms();
    for (unsigned i=0;i<N;i++) CHECK(fetch(c,fn,&ref)==NM_MEMORY);
    double hot = (ms()-start)/N;
    nm_isa_close(c);
    start = ms();
    for (unsigned i=0;i<D;i++) CHECK(reopen(dir,fn,&ref)==NM_DISK);
    double disk = (ms()-start)/D;
    alarm(0);
    char path[1024];
    only_file(dir,path);
    unsigned char original[32], rebuilt_hash[32];
    file_digest(path,original);
    for (int i=0;i<3;i++) {
        fp = fopen(path,"r+b");
        CHECK(fp);
        long offset = i==0 ? -1 : i==1 ? 4 : 16;
        CHECK(!fseek(fp,offset,i==0 ? SEEK_END : SEEK_SET));
        int byte = fgetc(fp);
        CHECK(byte!=EOF && !fseek(fp,-1,SEEK_CUR) && fputc(byte^1,fp)!=EOF && !fclose(fp));
        alarm(5);
        CHECK(reopen(dir,fn,&ref)==NM_COMPILED && reopen(dir,fn,&ref)==NM_DISK);
        alarm(0);
    }
    CHECK(!truncate(path,32));
    // Independent processes race to replace a truncated record.
    pid_t children[8];
    for (unsigned i=0;i<8;i++) {
        children[i]=fork();
        CHECK(children[i]>=0);
        if (!children[i]) {
            alarm(5);
            nm_isa_source s = reopen(dir,fn,&ref);
            _exit(s==NM_COMPILED ? 10 : 0);
        }
    }
    unsigned rebuilt = 0;
    for (unsigned i=0;i<8;i++) {
        int status;
        CHECK(waitpid(children[i],&status,0)==children[i] && WIFEXITED(status));
        CHECK(!WEXITSTATUS(status) || WEXITSTATUS(status)==10);
        rebuilt += WEXITSTATUS(status)==10;
    }
    only_file(dir,path);
    file_digest(path,rebuilt_hash);
    CHECK(!memcmp(original,rebuilt_hash,32));
    CHECK(rebuilt && reopen(dir,fn,&ref)==NM_DISK);
    c = nm_isa_open(dir);
    nm_isa_source s;
    alarm(5);
    CHECK(nm_isa_get(c,fn,64,&other,&s,err,sizeof(err)) && s==NM_COMPILED && other.local_size[0]==64);
    CHECK(fetch(c,fn,&ref)==NM_DISK);
    nm_metallib_fn_t wrong = *fn;
    wrong.name="missing";
    CHECK(!nm_isa_get(c,&wrong,32,&other,&s,err,sizeof(err)));
    wrong=*fn;
    wrong.bitcode_size=4;
    CHECK(!nm_isa_get(c,&wrong,32,&other,&s,err,sizeof(err)));
    alarm(0);
    nm_intel_cs_binary_dispose(&other);
    nm_intel_cs_binary_dispose(&ref);
    nm_isa_close(c);
    nm_metallib_dispose(&lib);
    free(data);
    printf("cold %.6f ms memory %.6f ms %.1fx disk %.6f ms %.1fx writers=%u/8\n",
           cold,hot,cold/hot,disk,cold/disk,rebuilt);
    return !audit_passed(audit_loaded_images()) || hot>=0.1 || disk>=0.1;
}
