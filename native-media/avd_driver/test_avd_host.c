// SPDX-License-Identifier: MIT
#include "xe_avd.h"
#include "../vdbox/encode_pak.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "%d: %s failed\n", __LINE__, #c); exit(1); } } while (0)
#include "../vdbox/av1_avp.h"
#include "../vdbox/av1_frame.h"
#include "../vdbox/vebox.h"
#include "../vdbox/hevc_hcp.h"
#include "../vdbox/xe_lpm.h"
#include <CoreVideo/CVPixelBuffer.h>
_Static_assert(XE_P010 == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, "x420");
#include "../xe_media/nv12.h"

static int32_t (*create)(avd_table **, const avd_input *, avd_info *);
static int32_t (*destroy)(avd_table *);

static void check_batch(avd_table *a, void *d, void *ctx, unsigned k, bool ten) {
    uint32_t words[MFX_SHORT_WORDS];
    REQUIRE(!mfx_picture(words, MFX_LONG_WORDS-1, 1, 0));
    size_t n;
    if (k == 1 || k == 2 || k == 4)
        n = encode_pak(words, MFX_SHORT_WORDS, k != 4 ? PAK_AVC : ten ? PAK_MAIN10 : PAK_MAIN,
                       64, 64, k == 1 ? 0 : k == 2 ? 51 : 26);
    else if (k == 5) n = ten ? av1_ten_picture(words, MFX_SHORT_WORDS, 1ull << 32, av1_ten_obu, sizeof av1_ten_obu) :
                              av1_avp(words, MFX_SHORT_WORDS, 1ull << 32, 8);
    else if (k == 6) n = vebox(words, MFX_SHORT_WORDS, 1ull << 32, ten ? VE_P010 : VE_NV12, false);
    else n = k == 3 ? hevc_hcp(words, MFX_LONG_WORDS, (hcp_picture){
        1ull << 32, ten ? 10u : 8u, ten ? MAIN10_BYTES : MAIN_BYTES}) :
        mfx_picture(words, MFX_LONG_WORDS, 1, 0);
    xe_param p = {.context=ctx, .key=XE_WORD_COUNT};
    xe_parameter get = (xe_parameter)a->get_context;
    REQUIRE(n && !get(d, &p) && p.value == n);
    for (unsigned i = 0; i < n; ++i) {
        p.key = XE_FIRST_WORD + i;
        REQUIRE(!get(d, &p) && p.value == words[i]);
    }
    p.key++;
    REQUIRE(get(d, &p) == 5);
    printf("offline AVD %s %zu/%zu DWORD PASS\n",
           k == 1 ? "AVC ENC" : k == 2 ? "AVC PAK" :
           k == 4 ? (ten ? "HEVC Encode Main10" : "HEVC Encode Main") :
           k == 5 ? (ten ? "AVP P010" : "AVP NV12") :
           k == 6 ? (ten ? "VEBOX P010" : "VEBOX NV12") :
           k == 3 ? (ten ? "Main10" : "Main") : "AVC", n, n);
}

static void exercise(bool live, bool early, bool ten) {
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
    avd_context_prefix desc[7] = {
        {.kind=1, .variant=512}, {.kind=32, .variant=64},
        {.kind=32, .variant=128}, {.kind=1, .variant=2048},
        {.kind=32, .variant=XE_HEVC_ENCODE},
        {.kind=1, .variant=XE_AV1_LAYOUT}, {.kind=1, .variant=XE_VEBOX_LAYOUT}
    };
    void *ptrs[7], *ctx[7] = {0};
    for (unsigned i = 0; i < 7; i++) {
        ptrs[i] = &desc[i];
        desc[i].width = desc[i].height = 64;
    }
    if (!live) desc[0].width = desc[0].height = 16;
    avd_pointer_list descriptors = {.count=7, .items=ptrs};
    xe_init init = {&descriptors, ctx};
    desc[2].width = 0;
    REQUIRE(a->create_contexts(d, &init) == 5 && !ctx[0]);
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
    if (live) {
        REQUIRE(a->create_contexts(d, &init) == 4 && !ctx[0]);
        descriptors.count = 5;
    }
    REQUIRE(!a->create_contexts(d, &init));
    avd_pointer_list boundary = {.count=descriptors.count, .items=ctx};
    REQUIRE(!((xe_list_op)a->delete_contexts)(d, &boundary));
    desc[2].width = desc[2].height = 64;
    REQUIRE(!a->create_contexts(d, &init));
    for (unsigned i = 0; i < descriptors.count; i++) REQUIRE(ctx[i]);
    for (unsigned k = 1; k <= 4; k++) {
        if (k == 3) continue;
        xe_param qp = {.context=ctx[k], .key=XE_QP};
        REQUIRE(!((xe_parameter)a->get_context)(d, &qp) && qp.value == 26);
        qp.value = k == 1 ? 0 : k == 2 ? 51 : 26;
        REQUIRE(!((xe_parameter)a->set_context)(d, &qp));
        unsigned valid = qp.value;
        qp.value = 52;
        REQUIRE(((xe_parameter)a->set_context)(d, &qp) == 5);
        qp.value = UINT32_MAX;
        REQUIRE(((xe_parameter)a->set_context)(d, &qp) == 5);
        REQUIRE(!((xe_parameter)a->get_context)(d, &qp) && qp.value == valid);
    }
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
    IOSurfaceRef s = bi_planar(ten ? 2 : 1);
    const size_t size = ten ? XE_P010_BYTES : XE_BYTES;
    CFIndex refs = CFGetRetainCount(s);
    xe_texture texture = {28, s};
    REQUIRE(((xe_import)a->allocate_resources)(d, &texture) == 5);
    texture.type = 14;
    if (ten && !live) {
        // x420 metadata cannot describe a one-byte luma layout.
        IOSurfaceRef malformed = make_planes(1, XE_P010);
        xe_texture bad = {14, malformed};
        REQUIRE(((xe_import)a->allocate_resources)(d, &bad) == 5);
        CFRelease(malformed);
    }
    REQUIRE(!((xe_import)a->allocate_resources)(d, &texture));
    REQUIRE(((xe_import)a->allocate_resources)(d, &texture) == 5);
    REQUIRE(CFGetRetainCount(s) == refs + 1);
    xe_transfer transfer = {.magic=XE_REPLAY, .engine=XE_MFX, .surface=s};
    avd_command cmd = {.kind=1, .variant=512, .context=ctx[0], .payload=&transfer, .discriminator=XE_REPLAY};
    void *head = &cmd, *token = NULL;
    avd_pointer_list commands = {.count=1, .items=&head}, outputs = {.count=1, .items=&token};
    if (!live) {
        // Matching format and allocation size do not confer import ownership.
        IOSurfaceRef other = bi_planar(ten ? 2 : 1);
        CFIndex before = CFGetRetainCount(other);
        transfer.surface = other;
        cmd.context = ctx[3];
        cmd.kind = desc[3].kind;
        cmd.variant = desc[3].variant;
        REQUIRE(a->schedule(d, &commands, &outputs) == 5 && !token);
        REQUIRE(CFGetRetainCount(other) == before && CFGetRetainCount(s) == refs + 1);
        transfer.surface = s;
        cmd.context = ctx[0];
        cmd.kind = desc[0].kind;
        cmd.variant = desc[0].variant;
        CFRelease(other);
    }
    REQUIRE(a->schedule(d, NULL, &outputs) == 5);
    cmd.next = &cmd;
    REQUIRE(a->schedule(d, &commands, &outputs) == 5);
    cmd.next = NULL;
    cmd.context = (void *)1;
    REQUIRE(a->schedule(d, &commands, &outputs) == 4);
    cmd.context = ctx[0];
    cmd.context = d; // wrong opaque handle type
    REQUIRE(a->schedule(d, &commands, &outputs) == 4);
    cmd.context = ctx[0];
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
    if (ten) REQUIRE(a->schedule(d, &commands, &outputs) == 5 && !token);
    if (live || ten) {
        cmd.context = ctx[1];
        cmd.kind = desc[1].kind;
        cmd.variant = desc[1].variant;
        if (live) REQUIRE(!((xe_release)a->release_raw)(d, 5));
        REQUIRE(a->schedule(d, &commands, &outputs) == 5 && !token);
        if (live) {
            r.bytes = 4095;
            REQUIRE(!((xe_alloc)a->allocate_raw)(d, &r));
            REQUIRE(a->schedule(d, &commands, &outputs) == 5 && !token);
            REQUIRE(!((xe_release)a->release_raw)(d, 5));
            r.bytes = 4096;
            REQUIRE(!((xe_alloc)a->allocate_raw)(d, &r));
        }
    }
    const unsigned routes[] = {ten ? 3u : 0u, 3, 1, 2, 4};
    for (unsigned i = 0; i < (live ? 5u : ten ? 4u : 7u); i++) {
        unsigned k = live ? routes[i] : (ten ? 3+i : i);
        bool encode = desc[k].kind == 32;
        cmd.context = ctx[k];
        cmd.kind = desc[k].kind;
        cmd.variant = desc[k].variant;
        transfer.engine = (live ? i == 1 : k == 6) ? XE_VEBOX : XE_MFX;
        if (encode || (!live && k >= 5)) {
            uint32_t engine = transfer.engine;
            transfer.engine = XE_RENDER;
            REQUIRE(a->schedule(d, &commands, &outputs) == 5);
            transfer.engine = engine;
        }
        if (live && encode) {
            REQUIRE(!((uintptr_t)raw[0] & 4095) && raw[0] != base);
            memset(raw[0], 0xcc, 4096);
        }
        avd_command tail = cmd;
        cmd.next = live ? NULL : &tail;
        REQUIRE(!IOSurfaceLock(s, 0, NULL));
        memset(base, 0xa5, size);
        REQUIRE(!IOSurfaceUnlock(s, 0, NULL));
        REQUIRE(!a->schedule(d, &commands, &outputs) && token);
        cmd.next = NULL;
        if (live && encode) REQUIRE(((xe_release)a->release_raw)(d, 5) == 5);
        if (early) break;
        entries[0] = (avd_status_entry){.event=token, .engine=transfer.engine};
        REQUIRE(!a->query_status(d, &list));
        unsigned test = entries[0].status;
        REQUIRE(test == 2 || (live && test == 1));
        entries[0].wait = 1;
        REQUIRE(!a->query_status(d, &list) && entries[0].status == 1 && entries[1].status == 1);
        entries[1] = entries[0];
        if (!live) {
            check_batch(a, d, ctx[k], k, ten);
            continue;
        }
        uint8_t expected[XE_P010_BYTES];
        memset(expected, 0xa5, size);
        if (encode) {
            uint8_t output[4096];
            memset(output, 0xcc, sizeof output);
            uint32_t marker = 0x24365870;
            uint64_t stamp = 0x9182736455463728ull;
            memcpy(output, &marker, 4);
            memcpy(output+8, &stamp, 8);
            REQUIRE(!memcmp(raw[0], output, sizeof output));
            REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
            REQUIRE(base == IOSurfaceGetBaseAddress(s) && !memcmp(base, expected, size));
            REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
            printf("GT1 VCS0 %s %s input unchanged %zu bytes PAT3 output 4096/4096 store=%08x post=%016llx\n",
                   k == 1 ? "ENC" : k == 2 ? "PAK" : "HEVC", ten ? "P010" : "NV12", size, marker, stamp);
            continue;
        }
        uint32_t store = 0x24365870u + i;
        uint64_t post = 0x9182736455463728ull + i;
        memcpy(expected, &store, 4);
        memcpy(expected + (ten ? 8192 : 4096), &post, 8);
        REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
        REQUIRE(base == IOSurfaceGetBaseAddress(s) && !memcmp(base, expected, size));
        REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
        printf("8086:7D55 GT1 %s Schedule -> QueryEvents test=%u wait=%u %s %zu/%zu store=%08x post=%016llx\n",
               i ? "VECS0" : "VCS0", test, entries[0].status, ten ? "P010" : "NV12", size, size, store, post);
    }
    if (early) {
        // The outstanding event owns the last driver reference to the surface.
        REQUIRE(!((xe_release)a->release_resources)(d, 14));
        REQUIRE(CFGetRetainCount(s) == refs + 1);
        void *other = NULL;
        REQUIRE(!a->create_driver(&other, &args) && other && other != d);
        REQUIRE(a->schedule(other, &commands, &outputs) == 4);
    } else {
        avd_pointer_list contexts = {.count=descriptors.count, .items=ctx};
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

#include "concurrent.h"
#include "handoff.h"

int main(int argc, char **argv) {
    bool child = argc == 5 && !strcmp(argv[2], "--live-import");
    REQUIRE(child || argc == 2 || (argc == 3 && !strcmp(argv[2], "--live")));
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
    if (child) {
        consume((IOSurfaceID)strtoul(argv[3], NULL, 10), atoi(argv[4]));
        REQUIRE(!dlclose(h));
        return 0;
    }
    concurrent(argc == 3);
    if (argc == 3) {
        handoff(argv[0], argv[1]);
        for (unsigned round = 0; round < 10; round++) {
            exercise(true, false, round % 2);
            printf("live round %u/10 released\n", round+1);
        }
    }
    else {
        exercise(false, false, false);
        exercise(false, false, true);
        exercise(false, true, false);
        puts("offline 0x88 lifecycle, negative cases and early destroy PASS");
    }
    REQUIRE(!dlclose(h));
}
