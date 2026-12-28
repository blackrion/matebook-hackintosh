// SPDX-License-Identifier: MIT
#pragma once
#include "air_to_intel.h"

// Bump for any change to AIR lowering, BRW revision, or dispatch ABI.
enum { NM_ISA_ABI = 12 };
typedef struct nm_isa_cache nm_isa_cache;
typedef enum { NM_COMPILED, NM_DISK, NM_MEMORY } nm_isa_source;

// Private directory, shared across processes. Join callers before destroying.
nm_isa_cache *nm_isa_open(const char *directory);
void nm_isa_close(nm_isa_cache *cache);
// Independent, unlinked compute kernels only. local_x is the default compile
// option. Each result belongs to the caller (nm_intel_cs_binary_dispose).
bool nm_isa_get(nm_isa_cache *cache, const nm_metallib_fn_t *fn, uint32_t local_x,
                nm_intel_cs_binary_t *out, nm_isa_source *source, char *err, size_t cap);
bool nm_isa_get_specialized(const nm_specialization *spec, nm_isa_cache *cache, const nm_metallib_fn_t *fn, uint32_t local_x,
                nm_intel_cs_binary_t *out, nm_isa_source *source, char *err, size_t cap);
