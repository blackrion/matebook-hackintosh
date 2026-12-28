// SPDX-License-Identifier: MIT
#pragma once
#include "../air/direct.h"
static bool decode_stage(const char *path, const char *name, nm_air_module_t *m, const uint8_t *hash) {
    FILE *f = fopen(path,"rb");
    if (!f) return false;
    if (fseek(f,0,SEEK_END)) { fclose(f); return false; }
    long len = ftell(f);
    rewind(f);
    uint8_t *bytes = len > 0 ? malloc(len) : NULL;
    nm_metallib_t lib = {0};
    bool ok = bytes && fread(bytes,1,len,f) == (size_t)len && direct(bytes,len,&lib);
    fclose(f);
    char err[256] = {0};
    const nm_metallib_fn_t *fn = ok ? nm_metallib_find(&lib,name) : NULL;
    ok = fn && (!hash || !memcmp(fn->hash,hash,sizeof(fn->hash))) && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,name,m,err,sizeof(err));
    if (!ok) fprintf(stderr,"%s: %s\n",name,err);
    nm_metallib_dispose(&lib);
    free(bytes);
    return ok;
}
