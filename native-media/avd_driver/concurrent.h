// SPDX-License-Identifier: MIT
// Host fixture. Each round publishes every event before any blocking wait.
#include <pthread.h>

typedef struct {
    avd_table *a;
    void *shared;
    bool live;
    unsigned lanes, arrived, generation;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
} group;

typedef struct { group *g; unsigned lane; } worker;

static void rendezvous(group *g) {
    REQUIRE(!pthread_mutex_lock(&g->mutex));
    unsigned generation = g->generation;
    if (++g->arrived == g->lanes) {
        g->arrived = 0;
        g->generation++;
        REQUIRE(!pthread_cond_broadcast(&g->changed));
    } else {
        while (g->generation == generation)
            REQUIRE(!pthread_cond_wait(&g->changed, &g->mutex));
    }
    REQUIRE(!pthread_mutex_unlock(&g->mutex));
}

static void *run_lane(void *arg) {
    worker *w = arg;
    group *g = w->g;
    unsigned lane = w->lane;
    avd_table *a = g->a;
    avd_driver_create args = {.accelerator=a};
    xe_delete remove = (xe_delete)a->delete_driver;
    void *d = NULL;
    if (g->live) REQUIRE(!a->create_driver(&d, &args));
    for (unsigned round = 0; round < (g->live ? 10u : 200u); round++) {
        bool shared = !g->live && round % 2;
        if (shared) d = g->shared;
        else if (!g->live) REQUIRE(!a->create_driver(&d, &args));
        unsigned route = g->live ? 1 : (lane + round) % 5;
        bool ten = g->live ? (lane + round) % 2 : route == 2 || (route >= 3 && round % 2);
        unsigned side = route ? 64 : 16;
        uint64_t variant = route == 0 ? 0x200 : route == 3 ? XE_AV1_LAYOUT :
                           route == 4 ? XE_VEBOX_LAYOUT : 0x800;
        IOSurfaceRef s = bi_planar(ten ? 2 : 1);
        CFIndex refs = CFGetRetainCount(s);
        xe_texture tex = {lane + 1, s};
        REQUIRE(!((xe_import)a->allocate_resources)(d, &tex));
        avd_context_prefix desc = {.kind=1, .variant=variant, .width=side, .height=side};
        void *ptr = &desc, *ctx = NULL;
        avd_pointer_list inputs = {.count=1, .items=&ptr}, contexts = {.count=1, .items=&ctx};
        xe_init init = {&inputs, &ctx};
        REQUIRE(!a->create_contexts(d, &init));
        unsigned tag = 0x100 + 16 * round + 2 * lane;
        xe_transfer t = {.magic=XE_REPLAY, .engine=(g->live ? lane == 2 : route == 4) ? XE_VEBOX : XE_MFX,
                         .instance=2, .signature=tag, .surface=s};
        avd_command cmd = {.kind=1, .variant=variant, .context=ctx, .discriminator=XE_REPLAY, .payload=&t};
        void *head = &cmd, *event = NULL;
        avd_pointer_list commands = {.count=1, .items=&head}, outputs = {.count=1, .items=&event};
        REQUIRE(a->schedule(d, &commands, &outputs) == 5 && !event);
        t.instance = lane == 1 && t.engine == XE_MFX;
        size_t size = IOSurfaceGetAllocSize(s);
        uint8_t expected[XE_P010_BYTES];
        REQUIRE(!IOSurfaceLock(s, 0, NULL));
        void *base = IOSurfaceGetBaseAddress(s);
        memset(base, tag, size);
        memset(expected, tag, size);
        REQUIRE(!IOSurfaceUnlock(s, 0, NULL));
        rendezvous(g);
        REQUIRE(!a->schedule(d, &commands, &outputs) && event);
        rendezvous(g);
        if (!g->live) {
            xe_param count = {.context=ctx, .key=XE_WORD_COUNT};
            REQUIRE(!((xe_parameter)a->get_context)(d, &count));
            const unsigned expected_words[] = {314, 221, 221, 325, 44};
            REQUIRE(count.value == expected_words[route]);
        }
        avd_status_entry entry = {.event=event, .engine=t.engine, .wait=1};
        avd_status_list list = {.count=1, .items=&entry};
        bool early = !g->live && round % 10 == 0;
        if (!early) {
            REQUIRE(!a->query_status(d, &list) && entry.status == 1);
            REQUIRE(!((xe_list_op)a->delete_contexts)(d, &contexts));
            REQUIRE(!a->create_contexts(d, &init) && ctx != cmd.context);
            REQUIRE(a->schedule(d, &commands, &outputs) == 4);
            REQUIRE(!((xe_list_op)a->delete_contexts)(d, &contexts));
            REQUIRE(!((xe_release)a->release_resources)(d, tex.type));
        }
        if (g->live) {
            unsigned delta = tag + (lane == 1 ? 2 : lane == 2 ? 1 : 0);
            uint32_t y = 0x24365870u + delta;
            uint64_t post = 0x9182736455463728ull + delta;
            memcpy(expected, &y, sizeof y);
            memcpy(expected + (ten ? 8192 : 4096), &post, sizeof post);
            REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
            REQUIRE(base == IOSurfaceGetBaseAddress(s) && !memcmp(base, expected, size));
            REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
            printf("GT1 concurrent %s %s round=%u %zu/%zu store=%08x post=%016llx fence=%016llx\n",
                   lane == 0 ? "VCS0" : lane == 1 ? "VCS1" : "VECS0", ten ? "P010" : "NV12",
                   round+1, size, size, y, post, 0x7d55000012345678ull + delta);
        } else if (!shared) {
            REQUIRE(!remove(d));
            REQUIRE(remove(d) == 5 && a->query_status(d, &list) == 5);
            REQUIRE(a->create_contexts(d, &init) == 5 && a->schedule(d, &commands, &outputs) == 5);
        }
        REQUIRE(CFGetRetainCount(s) == refs);
        CFRelease(s);
    }
    if (g->live) {
        REQUIRE(!remove(d));
    } else {
        // Race retirement against callers that have already obtained the ID.
        avd_status_entry entry = {.engine=XE_MFX};
        avd_status_list list = {.count=1, .items=&entry};
        rendezvous(g);
        if (!lane) REQUIRE(!remove(g->shared));
        else {
            int rc = a->query_status(g->shared, &list);
            REQUIRE((!rc && entry.status == 1) || rc == 5);
        }
        rendezvous(g);
        REQUIRE(a->query_status(g->shared, &list) == 5);
    }
    return NULL;
}

static void concurrent(bool live) {
    uint32_t service = live ? XE_LIVE : XE_OFFLINE, magic = XE_REPLAY;
    avd_input input = {.services=&service, .mask=1};
    memcpy(input.reserved0, &magic, sizeof magic);
    group g = {.live=live, .lanes=live ? 3u : 8u, .mutex=PTHREAD_MUTEX_INITIALIZER,
               .changed=PTHREAD_COND_INITIALIZER};
    avd_info info;
    REQUIRE(!create(&g.a, &input, &info));
    avd_driver_create args = {.accelerator=g.a};
    if (!live) REQUIRE(!g.a->create_driver(&g.shared, &args));
    pthread_t threads[8];
    worker workers[8];
    for (unsigned i = 0; i < g.lanes; i++) {
        workers[i] = (worker){&g, i};
        REQUIRE(!pthread_create(&threads[i], NULL, run_lane, &workers[i]));
    }
    for (unsigned i = 0; i < g.lanes; i++) REQUIRE(!pthread_join(threads[i], NULL));
    REQUIRE(!destroy(g.a) && destroy(g.a) == 5);
    REQUIRE(!pthread_cond_destroy(&g.changed) && !pthread_mutex_destroy(&g.mutex));
    puts(live ? "GT1 concurrent 3x10 PASS" : "offline concurrent 8x200 shared/private AVC Main Main10 AV1 VEBOX PASS");
}
