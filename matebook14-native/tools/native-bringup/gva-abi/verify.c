// SPDX-License-Identifier: MIT
#include "avd_abi_25g342.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    int (*trusted)(const char *) = dlsym(RTLD_DEFAULT, "gpu_bundle_is_path_trusted");
    if (!trusted) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    int trust = trusted(argv[1]);
    printf("gpu_bundle_is_path_trusted(%s) = %d\n", argv[1], trust);
    if (trust != 0) return 1;
    void *handle = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
    if (!handle) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    int32_t (*create)(avd_table **, const avd_input *, avd_info *) =
        dlsym(handle, "AVD_CreateAVDAccelerator");
    int32_t (*destroy)(avd_table *) = dlsym(handle, "AVD_DestroyAVDAccelerator");
    if (!create || !destroy) {
        fputs("missing AVD export\n", stderr);
        return 1;
    }
    avd_input input, before;
    avd_info info, saved;
    avd_table dummy = {0}, *out = &dummy;
    memset(&input, 0xa5, sizeof input);
    memset(&info, 0x5a, sizeof info);
    memcpy(&before, &input, sizeof before);
    memcpy(&saved, &info, sizeof saved);
    int32_t c = create(&out, &input, &info);
    int32_t d = destroy(NULL);
    printf("create=%#x out=%p destroy=%#x\n", (unsigned)c, (void *)out, (unsigned)d);
    if (c != -0x47564101 || out || d != -0x47564102 ||
        memcmp(&input, &before, sizeof input) || memcmp(&info, &saved, sizeof info) ||
        create(NULL, NULL, NULL) != c || destroy(&dummy) != d) return 1;
    return dlclose(handle) != 0;
}
