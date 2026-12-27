// SPDX-License-Identifier: MIT
#pragma once
#include "metallib.h"
#include <stdio.h>
#include <string.h>

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}

// Only the direct AIR64 slice counts. The GPU archives contain additional
// embedded MTLB headers which are not framework entry points.
static bool direct(const uint8_t *data, size_t size, nm_metallib_t *lib) {
    if (size >= 4 && !memcmp(data,"MTLB",4)) {
        char err[256];
        if (nm_metallib_parse(data,size,lib,err,sizeof(err))) return true;
        fprintf(stderr,"%s\n",err);
        return false;
    }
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
