// SPDX-License-Identifier: MIT
#pragma once
#include "../air/read_file.h"
#include "../air/direct.h"
static bool decode_stage(const char *path, const char *name, nm_air_module_t *m, const uint8_t *hash) {
    size_t len;
    uint8_t *bytes = nm_read_file(path, SIZE_MAX, &len);
    if (!bytes) return false;
    nm_metallib_t lib = {0};
    bool ok = direct(bytes,len,&lib);
    char err[256] = {0};
    const nm_metallib_fn_t *fn = ok ? nm_metallib_find(&lib,name) : NULL;
    ok = fn && (!hash || !memcmp(fn->hash,hash,sizeof(fn->hash))) && nm_air_bc_decode(fn->bitcode,fn->bitcode_size,name,m,err,sizeof(err));
    if (!ok) fprintf(stderr,"%s: %s\n",name,err);
    nm_metallib_dispose(&lib);
    free(bytes);
    return ok;
}
