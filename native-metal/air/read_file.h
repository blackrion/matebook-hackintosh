// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// Return an owned, nonempty buffer. Publish its size only after a complete read.
static inline uint8_t *nm_read_file(const char *path, size_t limit, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    long length = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    uint8_t *data = NULL;
    if (length > 0 && (size_t)length <= limit && !fseek(file, 0, SEEK_SET))
        data = malloc(length);
    if (data && fread(data, 1, length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    if (data) *size = length;
    return data;
}
