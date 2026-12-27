// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NM_AIR_STAGE_VERTEX = 0,
    NM_AIR_STAGE_FRAGMENT = 1,
    NM_AIR_STAGE_KERNEL = 2,
    NM_AIR_STAGE_UNKNOWN = 255,
} nm_air_stage_t;

typedef struct {
    const char *name;          // Points inside metallib buffer (NUL-terminated)
    nm_air_stage_t stage;
    uint8_t hash[32];
    const uint8_t *bitcode;    // Unwrapped raw LLVM bitcode starting with "BC\xC0\xDE"
    size_t bitcode_size;
} nm_metallib_fn_t;

typedef struct {
    nm_metallib_fn_t *functions;
    size_t function_count;
} nm_metallib_t;

// Parse a .metallib buffer in-place (borrowed slices remain valid while `buf` is alive).
bool nm_metallib_parse(const uint8_t *buf, size_t len, nm_metallib_t *out, char *err, size_t err_cap);
const nm_metallib_fn_t *nm_metallib_find(const nm_metallib_t *lib, const char *name);
void nm_metallib_dispose(nm_metallib_t *lib);

#ifdef __cplusplus
}
#endif
