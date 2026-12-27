// SPDX-License-Identifier: MIT
#include "../compiler/air_render.h"
#include "../compiler/air_to_intel.h"
#include "image_audit.h"
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#ifdef NDEBUG
#error QuartzCore requires Mesa validation
#endif

typedef struct { unsigned count, air, nir, isa; } stats;
typedef struct { char reason[256]; unsigned count; } failure;

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}

// Only the direct AIR64 slice counts. The GPU archives contain additional
// embedded MTLB headers which are not framework entry points.
static bool direct(const uint8_t *data, size_t size, nm_metallib_t *lib) {
    if (size < 8 || be32(data) != 0xcafebabe || be32(data+4) > (size-8)/20) return false;
    for (unsigned i = 0; i < be32(data+4); i++) {
        const uint8_t *arch = data + 8 + 20*i;
        if (be32(arch) != 0x01000017) continue;
        size_t off = be32(arch+8), len = be32(arch+12);
        if (off > size || len > size-off) return false;
        char err[256];
        if (nm_metallib_parse(data+off,len,lib,err,sizeof(err))) return true;
        fprintf(stderr,"%s\n",err);
        return false;
    }
    return false;
}

static int ranked(const void *a, const void *b) {
    const failure *x = a, *y = b;
    return x->count == y->count ? strcmp(x->reason,y->reason) : x->count < y->count ? 1 : -1;
}

static void record(failure *list, unsigned *count, const char *err) {
    char key[256];
    unsigned block, code, inst, subop;
    if (sscanf(err,"block=%u record=%u",&block,&code) == 2) {
        const char *op = "";
        if (block == 12) {
            switch (code) {
            case 8: op = " SHUFFLEVECTOR"; break;
            case 12: op = " SWITCH"; break;
            case 19: op = " ALLOCA"; break;
            case 29: op = " VSELECT"; break;
            case 34: op = " CALL"; break;
            }
        }
        snprintf(key,sizeof(key),"block=%u record=%u%s",block,code,op);
    } else if (sscanf(err,"#%u CALL subop=%u",&inst,&subop) == 2 && strrchr(err,' '))
        snprintf(key,sizeof(key),"CALL %.240s",strrchr(err,' ')+1);
    else if (sscanf(err,"#%u",&inst) == 1 && strchr(err,' '))
        snprintf(key,sizeof(key),"%s",strchr(err,' ')+1);
    else snprintf(key,sizeof(key),"%s",err);
    unsigned i = 0;
    while (i < *count && strcmp(list[i].reason,key)) i++;
    if (i == *count) {
        strcpy(list[i].reason,key);
        (*count)++;
    }
    list[i].count++;
}

int main(void) {
    FILE *fp = fopen("/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib","rb");
    struct stat st;
    if (!fp || fstat(fileno(fp),&st) || st.st_size <= 0) return 1;
    uint8_t *data = mmap(NULL,st.st_size,PROT_READ,MAP_PRIVATE,fileno(fp),0);
    fclose(fp);
    nm_metallib_t lib = {0};
    if (data == MAP_FAILED || !direct(data,st.st_size,&lib) || lib.function_count != 180) return 1;
    stats totals[5] = {0};
    const char *label[] = {"VS","FS","CS","total","imageblock"};
    failure failures[180] = {0};
    unsigned count = 0;
    for (size_t i = 0; i < lib.function_count; i++) {
        nm_metallib_fn_t *f = &lib.functions[i];
        if (f->stage > NM_AIR_STAGE_KERNEL) return 1;
        bool tile = memmem(f->bitcode,f->bitcode_size,"imageblock",10) != NULL;
        printf("%s %s%s ",label[f->stage],f->name,tile ? " [imageblock]" : "");
        fflush(stdout);
        char err[768];
        nm_air_module_t m;
        bool ok = nm_air_bc_decode(f->bitcode,f->bitcode_size,f->name,&m,err,sizeof(err));
        if (ok && m.stage != f->stage) return 1;
        bool valid = false;
        unsigned bytes = 0;
        if (ok && f->stage == NM_AIR_STAGE_KERNEL) {
            nm_intel_cs_binary_t cs;
            if (nm_compile_air_to_intel_cs(&m,32,&cs,err,sizeof(err))) bytes = cs.binary_size;
            valid = cs.validated;
            nm_intel_cs_binary_dispose(&cs);
        } else if (ok) bytes = nm_compile_stage(&m,&valid,err,sizeof(err));
        printf("AIR=%d NIR=%d ISA=%uB %s\n",ok,valid,bytes,err);
        if (bytes && !valid) return 1;
        if (!bytes && !tile) record(failures,&count,err);
        for (unsigned j = 0; j < 5; j++) {
            if (j != f->stage && j != 3 && !(tile && j == 4)) continue;
            totals[j].count++;
            totals[j].air += ok;
            totals[j].nir += valid;
            totals[j].isa += bytes != 0;
        }
        nm_air_module_dispose(&m);
    }
    qsort(failures,count,sizeof(*failures),ranked);
    for (unsigned i = 0; i < count; i++)
        printf("non-imageblock %u %s\n",failures[i].count,failures[i].reason);
    for (unsigned j = 0; j < 5; j++) {
        stats t = totals[j];
        printf("%s AIR=%u/%u NIR=%u/%u ISA=%u/%u\n",label[j],t.air,t.count,t.nir,t.count,t.isa,t.count);
    }
    nm_metallib_dispose(&lib);
    munmap(data,st.st_size);
    return !(totals[0].count == 37 && totals[1].count == 119 && totals[2].count == 24 &&
             totals[4].count == 16 && totals[0].isa >= 29 && totals[1].isa >= 108 &&
             totals[3].air >= 150 && audit_passed(audit_loaded_images()));
}
