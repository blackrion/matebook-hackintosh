// SPDX-License-Identifier: MIT
#include "avd_abi_25g342.h"
#include "presentation.h"
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

void test_presentation(const xe_presentation *);
void test_stream(const xe_presentation *, unsigned, unsigned);

static int32_t (*create)(avd_table **, const avd_input *, avd_info *);
static int32_t (*destroy)(avd_table *);
static avd_table *shared;
static atomic_uint retired;

static void *worker(void *unused) {
    (void)unused;
    uint32_t services[32] = {0};
    avd_input input = {.services=services, .mask=1};
    for (unsigned i = 0; i < 200; ++i) {
        avd_info info;
        memset(&info, 0xff, sizeof info);
        avd_table *a = NULL;
        assert(!create(&a, &input, &info) && a && a->private_data);
        assert(info.renderer == 0x01080001 && info.capabilities);
        assert(!memcmp(info.name_prefix, "XeVADriver", sizeof "XeVADriver"));
        assert(!memcmp(info.capabilities, (uint32_t[5]){0}, 20));
        assert(!a->reserved28 && !a->reserved40 && !a->delete_driver);
        avd_driver_create args = {.accelerator=a};
        void *driver = a;
        assert(a->schedule(NULL, NULL, NULL) == 5 && a->query_status(NULL, NULL) == 5);
        assert(a->create_contexts(NULL, NULL) == 5);
        assert(a->create_driver(&driver, &args) == 4 && !driver);
        args.selector = 32;
        assert(a->create_driver(&driver, &args) == 5 && !driver);
        const xe_presentation *api = a->private_data;
        assert(api->count == 12);
        xe_route route = api->caps[i % api->count].route;
        assert(api->query(&route, 2880, 1920));
        route.profile = UINT32_MAX;
        assert(!api->query(&route, 2880, 1920));
        test_stream(api, 120, 32);
        input.mask = 0;
        avd_table *bad = a;
        assert(create(&bad, &input, &info) == 5 && !bad && !info.capabilities);
        input.mask = 1;
        assert(!destroy(a));
    }
    return NULL;
}

static void *race_destroy(void *unused) {
    (void)unused;
    int rc = destroy(shared);
    if (!rc) atomic_fetch_add(&retired, 1);
    else assert(rc == 5);
    return NULL;
}

static void parallel(void *(*run)(void *)) {
    pthread_t threads[8];
    for (unsigned i=0; i<8; i++) assert(!pthread_create(&threads[i], NULL, run, NULL));
    for (unsigned i=0; i<8; i++) assert(!pthread_join(threads[i], NULL));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int (*trusted)(const char *) = dlsym(RTLD_DEFAULT, "gpu_bundle_is_path_trusted");
    assert(trusted && !trusted(argv[1]));
    printf("gpu_bundle_is_path_trusted=0 %s\n", argv[1]);
    void *h = dlopen(argv[1], RTLD_LAZY | RTLD_LOCAL | RTLD_FIRST);
    assert(h);
    create = dlsym(h, "AVD_CreateAVDAccelerator");
    destroy = dlsym(h, "AVD_DestroyAVDAccelerator");
    assert(create && destroy);
    avd_info info;
    avd_table dummy = {0}, *a = &dummy;
    avd_input input = {0};
    assert(destroy(NULL) == 5 && destroy(&dummy) == 5);
    assert(create(NULL, &input, &info) == 5);
    assert(create(&a, NULL, &info) == 5 && !a);
    assert(create(&a, &input, NULL) == 5 && !a);
    input.mask = 1;
    assert(create(&a, &input, &info) == 5 && !a);
    uint32_t services[32] = {0};
    input.services = services;
    input.mask = 0;
    assert(create(&a, &input, &info) == 5 && !a);
    input.mask = 1;
    // The private fixture's opt-in must not select a transport in this image.
    memcpy(input.reserved0, "VAEX", 4);
    assert(create(&a, &input, &info) == 5 && !a && !info.capabilities);
    memset(input.reserved0, 0, sizeof input.reserved0);
    input.reserved14[sizeof input.reserved14 - 1] = 1;
    assert(create(&a, &input, &info) == 5 && !a);
    input.reserved14[sizeof input.reserved14 - 1] = 0;
    assert(!create(&shared, &input, &info));
    test_presentation(shared->private_data);
    parallel(worker);
    // No new allocations while racing repeated destruction of a raw ABI pointer.
    parallel(race_destroy);
    assert(atomic_load(&retired) == 1 && destroy(shared) == 5);
    assert(!dlclose(h));
    puts("25G342 ordinary factory 8x200 + contested destroy PASS");
}
