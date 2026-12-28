// SPDX-License-Identifier: MIT
// Only the fixed MI batch in transport.c can reach a queue.
#include "transport.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "failed: %s\n", #x); exit(1); } } while (0)
#include "../xe_media/nv12.h"

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "--live")) return 64;
    xe_device *device = xe_open();
    REQUIRE(device);
    const char *engines[] = {"VCS0", "VECS0", "VCS1"};
    for (unsigned scale = 1; scale <= 2; ++scale) {
        size_t offset = 1920 * 1080 * scale;
        size_t bytes = (offset + offset/2 + 4095) & ~(size_t)4095;
        IOSurfaceRef s = fixture_size(scale, scale == 2 ? XE_P010 : 0x34323076, 0, 1920, 1080);
        uint8_t *expected = malloc(bytes);
        REQUIRE(expected && !IOSurfaceLock(s, 0, NULL));
        uint8_t *base = IOSurfaceGetBaseAddress(s);
        REQUIRE(base && IOSurfaceGetBaseAddressOfPlane(s, 0) == base);
        REQUIRE(IOSurfaceGetBaseAddressOfPlane(s, 1) == base + offset);
        for (unsigned p = 0; p < 2; ++p) {
            REQUIRE(IOSurfaceGetBytesPerRowOfPlane(s, p) == 1920 * scale);
            REQUIRE(IOSurfaceGetHeightOfPlane(s, p) == (1080u >> p));
        }
        for (size_t k = 0; k < bytes; ++k) expected[k] = (uint8_t)(k ^ (k >> 12));
        memcpy(base, expected, bytes);
        REQUIRE(!IOSurfaceUnlock(s, 0, NULL));
        for (unsigned i = 0; i < 3; ++i) {
            unsigned tag = 0x500 + scale;
            xe_job *job = xe_submit(device, i, tag, s, NULL);
            REQUIRE(job);
            uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            REQUIRE(xe_poll(job, true) == 1);
            uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
            REQUIRE(xe_finish(job));
            uint32_t y = 0x24365870u + tag + i;
            uint64_t uv = 0x9182736455463728ull + tag + i;
            memcpy(expected, &y, 4);
            memcpy(expected + offset, &uv, 8);
            REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
            REQUIRE(!memcmp(expected, IOSurfaceGetBaseAddress(s), bytes));
            REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
            printf("%s %s 1920x1080 MI 12 B written, %zu/%zu B checked wait=%.3f us\n",
                   engines[i], scale == 2 ? "P010" : "NV12", bytes, bytes, elapsed/1000.);
        }
        free(expected);
        CFRelease(s);
    }
    xe_close(device);
    return 0;
}
