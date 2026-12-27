// SPDX-License-Identifier: MIT
#pragma once
#include "../air/air_bc.h"

// Private little-endian Xe-LPG pipeline archive. The caller owns all write
// inputs. Read views borrow storage until nm_archive_close.
enum { NM_COMPUTE=1, NM_RENDER=2, NM_ARCHIVE_LIMIT=64 };
typedef struct {
    uint8_t key[32];
    uint32_t kind, metadata_size, isa_size, fragment_size;
    const uint8_t *metadata, *isa, *fragment;
} nm_pipeline;

typedef struct {
    nm_pipeline entries[NM_ARCHIVE_LIMIT];
    unsigned count;
    uint8_t *storage;
} nm_archive;

bool nm_pipeline_key(nm_pipeline *p, const void *library, size_t size,
                     const char *entry, const char *fragment, uint32_t options,
                     const nm_specialization *spec);
bool nm_archive_write(const char *path, const nm_pipeline *entries, unsigned count);
bool nm_archive_read(const char *path, nm_archive *out);
const nm_pipeline *nm_archive_find(const nm_archive *a, const uint8_t key[32]);
void nm_archive_close(nm_archive *a);
