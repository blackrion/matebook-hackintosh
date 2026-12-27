// SPDX-License-Identifier: MIT
#include "xe_avd.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "%d: %s failed\n", __LINE__, #c); exit(1); } } while (0)
enum { Y_SIZE = 4096, SIZE = XE_BYTES };
#include "../xe_media/nv12.h"

static int32_t (*create)(avd_table **, const avd_input *, avd_info *);
static int32_t (*destroy)(avd_table *);

static void exercise(bool live, bool early) {
    uint32_t service = live ? XE_LIVE : XE_OFFLINE, magic = XE_REPLAY;
    avd_input input = {.services = &service, .mask = 1};
    avd_info info;
    avd_table dummy = {0}, *a = &dummy;
    REQUIRE(create(&a, &input, &info) == 5 && !a);
    memcpy(input.reserved0, &magic, sizeof magic);
    REQUIRE(create(NULL, &input, &info) == 5 && destroy(NULL) == 5);
    REQUIRE(create(&a, NULL, &info) == 5 && !a);
    REQUIRE(create(&a, &input, NULL) == 5 && !a);
    REQUIRE(!create(&a, &input, &info) && a && a->private_data);
    xe_caps *caps = info.capabilities;
    REQUIRE(info.renderer == 0x7d55 && !strcmp(info.name_prefix, "XeVADriver"));
    REQUIRE(caps && caps->count == 36 && caps->engines == 3 && caps->ids[1] == XE_MFX);
    void *d = a;
    avd_driver_create args = {.accelerator = a, .selector = 32};
    REQUIRE(a->create_driver(&d, &args) == 5 && !d);
    args.selector = 1;
    REQUIRE(a->create_driver(&d, &args) == 5 && !d);
    args.selector = 0;
    REQUIRE(!a->create_driver(&d, &args) && d);
    avd_context_prefix desc[4] = {
        {.kind=1, .variant=512}, {.kind=32, .variant=64},
        {.kind=32, .variant=128}, {.kind=1, .variant=2048}
    };
    void *ptrs[4], *ctx[4] = {0};
    for (unsigned i = 0; i < 4; i++) {
        ptrs[i] = &desc[i];
        desc[i].width = desc[i].height = 64;
    }
    avd_pointer_list descriptors = {.count=4, .items=ptrs};
    xe_init init = {&descriptors, ctx};
    desc[2].width = 7681;
    REQUIRE(a->create_contexts(d, &init) == 5 && !ctx[0]);
    desc[2].width = 7680;
    desc[2].height = 4321;
    REQUIRE(a->create_contexts(d, &init) == 5);
    desc[2].height = 4320;
    desc[2].variant++;
    REQUIRE(a->create_contexts(d, &init) == 4);
    desc[2].variant--;
    desc[2].kind++;
    REQUIRE(a->create_contexts(d, &init) == 4);
    desc[2].kind--;
    REQUIRE(!a->create_contexts(d, &init));
    for (unsigned i = 0; i < 4; i++) REQUIRE(ctx[i]);
    xe_param p = {.key=1, .value=9};
    REQUIRE(!((xe_parameter)a->set_driver)(d, &p));
    p.context = ctx[0];
    p.value = 13;
    REQUIRE(!((xe_parameter)a->set_context)(d, &p));
    p.value = 0;
    REQUIRE(!((xe_parameter)a->get_context)(d, &p) && p.value == 13);
    p.context = NULL;
    REQUIRE(!((xe_parameter)a->get_driver)(d, &p) && p.value == 9);
    p.key++;
    REQUIRE(((xe_parameter)a->set_driver)(d, &p) == 5);
    void *raw[2];
    xe_raw r = {.bytes=4096, .planes=1, .count=2, .items=raw};
    REQUIRE(((xe_alloc)a->allocate_raw)(d, &r) == 5);
    r.tag = XE_RAW;
    r.count = UINT32_MAX;
    REQUIRE(((xe_alloc)a->allocate_raw)(d, &r) == 5);
    r.count = 2;
    REQUIRE(!((xe_alloc)a->allocate_raw)(d, &r) && raw[0] && raw[1] != raw[0]);
    memset(raw[1], 42, 4096);
    REQUIRE(!((xe_release)a->release_raw)(d, 0));
    REQUIRE(((xe_release)a->release_raw)(d, 0) == 5);
    r.type = 5;
    REQUIRE(!((xe_alloc)a->allocate_raw)(d, &r));
    IOSurfaceRef s = nv12();
    CFIndex refs = CFGetRetainCount(s);
    xe_texture texture = {28, s};
    REQUIRE(((xe_import)a->allocate_resources)(d, &texture) == 5);
    texture.type = 14;
    REQUIRE(!((xe_import)a->allocate_resources)(d, &texture));
    REQUIRE(((xe_import)a->allocate_resources)(d, &texture) == 5);
    REQUIRE(CFGetRetainCount(s) == refs + 1);
    xe_transfer transfer = {.magic=XE_REPLAY, .engine=XE_MFX, .surface=s};
    avd_command cmd = {.kind=1, .variant=512, .context=ctx[0], .payload=&transfer, .discriminator=XE_REPLAY};
    void *head = &cmd, *token = NULL;
    avd_pointer_list commands = {.count=1, .items=&head}, outputs = {.count=1, .items=&token};
    REQUIRE(a->schedule(d, NULL, &outputs) == 5);
    cmd.next = &cmd;
    REQUIRE(a->schedule(d, &commands, &outputs) == 5);
    cmd.next = NULL;
    cmd.context = (void *)1;
    REQUIRE(a->schedule(d, &commands, &outputs) == 4);
    cmd.context = ctx[0];
    unsigned char saved[8];
    memcpy(saved, ctx[0], 8);
    memset(ctx[0], 0, 8);
    REQUIRE(a->schedule(d, &commands, &outputs) == 4);
    memcpy(ctx[0], saved, 8);
    REQUIRE(!token);
    avd_status_entry entries[2] = {{.engine=XE_RENDER}, {.engine=XE_RENDER}};
    avd_status_list list = {.count=2, .items=entries};
    REQUIRE(!a->query_status(d, &list) && entries[0].status == 1);
    entries[0].engine = 0;
    REQUIRE(a->query_status(d, &list) == 6 && entries[0].status == 3);
    entries[0].engine = XE_MFX;
    entries[0].event = (void *)1;
    REQUIRE(a->query_status(d, &list) == 5 && entries[0].status == 3);
    uint8_t *base = IOSurfaceGetBaseAddress(s);
    for (unsigned i = 0; i < (live ? 2u : 4u); i++) {
        unsigned k = live && i ? 3 : i;
        cmd.context = ctx[k];
        cmd.kind = desc[k].kind;
        cmd.variant = desc[k].variant;
        transfer.engine = i == 1 ? XE_VEBOX : i == 2 ? XE_RENDER : XE_MFX;
        avd_command tail = cmd;
        cmd.next = live ? NULL : &tail;
        REQUIRE(!IOSurfaceLock(s, 0, NULL));
        memset(base, 0xa5, SIZE);
        REQUIRE(!IOSurfaceUnlock(s, 0, NULL));
        REQUIRE(!a->schedule(d, &commands, &outputs) && token);
        cmd.next = NULL;
        if (early) break;
        entries[0] = (avd_status_entry){.event=token, .engine=transfer.engine};
        REQUIRE(!a->query_status(d, &list));
        unsigned test = entries[0].status;
        REQUIRE(test == 2 || (live && test == 1));
        entries[0].wait = 1;
        REQUIRE(!a->query_status(d, &list) && entries[0].status == 1 && entries[1].status == 1);
        entries[1] = entries[0];
        if (!live) continue;
        uint8_t expected[SIZE];
        memset(expected, 0xa5, SIZE);
        uint32_t store = 0x24365870u + i;
        uint64_t post = 0x9182736455463728ull + i;
        memcpy(expected, &store, 4);
        memcpy(expected + Y_SIZE, &post, 8);
        REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
        REQUIRE(base == IOSurfaceGetBaseAddress(s) && !memcmp(base, expected, SIZE));
        REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
        printf("8086:7D55 GT1 %s Schedule -> QueryEvents test=%u wait=%u NV12 %d/%d store=%08x post=%016llx\n",
               i ? "VECS0" : "VCS0", test, entries[0].status, SIZE, SIZE, store, post);
    }
    if (early) {
        // The outstanding event owns the last driver reference to the surface.
        REQUIRE(!((xe_release)a->release_resources)(d, 14));
        REQUIRE(CFGetRetainCount(s) == refs + 1);
        void *other = NULL;
        REQUIRE(!a->create_driver(&other, &args) && other && other != d);
        REQUIRE(a->schedule(other, &commands, &outputs) == 4);
    } else {
        avd_pointer_list contexts = {.count=4, .items=ctx};
        REQUIRE(!((xe_list_op)a->delete_contexts)(d, &contexts));
        REQUIRE(a->schedule(d, &commands, &outputs) == 4);
        REQUIRE(!((xe_release)a->release_resources)(d, 14));
        REQUIRE(!((xe_release)a->release_raw)(d, 5));
        REQUIRE(!((xe_delete)a->delete_driver)(d));
    }
    REQUIRE(!destroy(a));
    REQUIRE(CFGetRetainCount(s) == refs);
    CFRelease(s);
}

int main(int argc, char **argv) {
    REQUIRE(argc == 2 || (argc == 3 && !strcmp(argv[2], "--live")));
    int (*trusted)(const char *) = dlsym(RTLD_DEFAULT, "gpu_bundle_is_path_trusted");
    REQUIRE(trusted);
    int result = trusted(argv[1]);
    printf("gpu_bundle_is_path_trusted=%d %s\n", result, argv[1]);
    REQUIRE(!result);
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
    if (!h) fprintf(stderr, "%s\n", dlerror());
    REQUIRE(h);
    create = dlsym(h, "AVD_CreateAVDAccelerator");
    destroy = dlsym(h, "AVD_DestroyAVDAccelerator");
    REQUIRE(create && destroy);
    if (argc == 3) exercise(true, false);
    else {
        exercise(false, false);
        exercise(false, true);
        puts("offline 0x88 lifecycle, negative cases and early destroy PASS");
    }
    REQUIRE(!dlclose(h));
}
