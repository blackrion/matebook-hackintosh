// SPDX-License-Identifier: MIT
#pragma once

#include <mach-o/dyld.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    bool vulkan, llvm, nvmtl, spirv, avcodec;
} image_audit_t;

static inline image_audit_t audit_loaded_images(void) {
    image_audit_t result = {0};
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; ++i) {
        const char *name = _dyld_get_image_name(i);
        if (!name) continue;
        // Also loaded by an IOKit-only process on 25G342. This is the
        // FlatBuffers support library, distinct from the LLVM compiler.
        if (strcmp(name, "/System/Library/PrivateFrameworks/GPUCompiler.framework/"
                         "Versions/32023/Libraries/libllvm-flatbuffers.dylib") == 0) {
            printf("  system_image : %s\n", name);
            continue;
        }
        if (strcasestr(name, "vulkan") || strcasestr(name, "libanv")) result.vulkan = true;
        else if (strcasestr(name, "libllvm")) result.llvm = true;
        else if (strcasestr(name, "nvmtl")) result.nvmtl = true;
        else if (strcasestr(name, "spirv")) result.spirv = true;
        else if (strcasestr(name, "libavcodec")) result.avcodec = true;
        else continue;
        fprintf(stderr, "Unexpected image loaded: %s\n", name);
    }
    return result;
}

static inline bool audit_passed(image_audit_t a) {
    return !a.vulkan && !a.llvm && !a.nvmtl && !a.spirv && !a.avcodec;
}
