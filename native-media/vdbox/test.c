// SPDX-License-Identifier: MIT
#include "avc.h"
#include "mi.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    uint32_t batch[10];
    const uint32_t mi[] = {0x10000002, 4, 1, 9, 0x13004003, 8, 2, 7, 3, 0x05000000};
    assert(media_batch(batch, 0x100000004, 0x200000008, 9, 0x300000007));
    assert(!memcmp(batch, mi, sizeof mi));
    assert(!media_batch(batch, 2, 8, 0, 0));
    assert(!media_batch(batch, 4, 12, 0, 0));
    assert(!media_batch(batch, 4, 1ull << 48, 0, 0));
    struct avc_fields f;
    const struct avc_fields golden = {
        {0x70000003, 0x202}, {0x70010004, 0, 0x3c00f0, 0x480001f9, 16, 16},
        {0x7002003f, 0, 0, 0, 0x12340000, 0xabcd}
    };
    assert(avc_fields_nv12(&f, 16, 16, 64, 16, 0xabcd12340000));
    assert(!memcmp(&f, &golden, sizeof f));
    assert(!avc_fields_nv12(&f, 0, 16, 64, 16, 64));
    assert(!avc_fields_nv12(&f, 17, 16, 64, 16, 64));
    assert(!avc_fields_nv12(&f, 16, 16, 15, 16, 64));
    assert(!avc_fields_nv12(&f, 16, 16, 64, 15, 64));
    assert(!avc_fields_nv12(&f, 16, 16, 64, 16, 65));
    assert(!avc_fields_nv12(&f, 16, 16, 64, 16, 1ull << 48));
    puts("MI and isolated MFX fields PASS (no decode)");
}
