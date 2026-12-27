// SPDX-License-Identifier: MIT
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;

static void mark(IOSurfaceRef s, unsigned index, unsigned tag) {
    uint32_t service = XE_LIVE, magic = XE_REPLAY;
    avd_input input = {.services=&service, .mask=1};
    memcpy(input.reserved0, &magic, sizeof magic);
    avd_info info;
    avd_table *a = NULL;
    REQUIRE(!create(&a, &input, &info));
    avd_driver_create args = {.accelerator=a};
    void *d = NULL, *ctx = NULL;
    REQUIRE(!a->create_driver(&d, &args));
    xe_texture tex = {1, s};
    REQUIRE(!((xe_import)a->allocate_resources)(d, &tex));
    avd_context_prefix desc = {.kind=1, .variant=0x800, .width=64, .height=64};
    void *ptr = &desc;
    avd_pointer_list inputs = {.count=1, .items=&ptr};
    xe_init init = {&inputs, &ctx};
    REQUIRE(!a->create_contexts(d, &init));
    xe_transfer t = {.magic=XE_REPLAY, .engine=index == 1 ? XE_VEBOX : XE_MFX,
                     .instance=index == 2, .signature=tag, .surface=s};
    avd_command cmd = {.kind=1, .variant=0x800, .context=ctx, .discriminator=XE_REPLAY, .payload=&t};
    void *head = &cmd, *event = NULL;
    avd_pointer_list commands = {.count=1, .items=&head}, outputs = {.count=1, .items=&event};
    REQUIRE(!a->schedule(d, &commands, &outputs) && event);
    avd_status_entry entry = {.event=event, .engine=t.engine, .wait=1};
    avd_status_list list = {.count=1, .items=&entry};
    REQUIRE(!a->query_status(d, &list) && entry.status == 1);
    REQUIRE(!((xe_delete)a->delete_driver)(d));
    REQUIRE(!destroy(a));
}

static void check_mark(IOSurfaceRef s, unsigned test, bool returned) {
    unsigned scale = 1 + test%2;
    unsigned delta = 0x800 + 8*test + (returned ? 5 : test/2*2);
    uint32_t y = 0x24365870u + delta;
    uint64_t uv = 0x9182736455463728ull + delta;
    uint8_t expected[XE_P010_BYTES];
    memset(expected, 0xa0+test, sizeof expected);
    memcpy(expected, &y, 4);
    memcpy(expected+4096*scale, &uv, 8);
    REQUIRE(IOSurfaceGetAllocSize(s) == (scale == 2 ? XE_P010_BYTES : XE_BYTES));
    REQUIRE(IOSurfaceGetPixelFormat(s) == (scale == 2 ? XE_P010 : 0x34323076));
    REQUIRE(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
    REQUIRE(!memcmp(expected, IOSurfaceGetBaseAddress(s), IOSurfaceGetAllocSize(s)));
    REQUIRE(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
}

static void consume(IOSurfaceID id, unsigned test) {
    REQUIRE(test < 4 && id);
    IOSurfaceRef s = IOSurfaceLookup(id);
    REQUIRE(s && IOSurfaceGetID(s) == id);
    check_mark(s, test, false);
    mark(s, 1, 0x804 + 8*test);
    check_mark(s, test, true);
    CFRelease(s);
}

static void handoff(char *host, char *bin) {
    for (unsigned test = 0; test < 4; test++) {
        IOSurfaceRef s = fixture_planes(1+test%2, test%2 ? XE_P010 : 0x34323076, 1);
        REQUIRE(!IOSurfaceLock(s, 0, NULL));
        memset(IOSurfaceGetBaseAddress(s), 0xa0+test, IOSurfaceGetAllocSize(s));
        REQUIRE(!IOSurfaceUnlock(s, 0, NULL));
        mark(s, test/2*2, 0x800 + 8*test);
        check_mark(s, test, false);
        char id[16], number[16];
        snprintf(id, sizeof id, "%u", IOSurfaceGetID(s));
        snprintf(number, sizeof number, "%u", test);
        char *args[] = {"/usr/bin/leaks", "--atExit", "--", host, bin, "--live-import", id, number, NULL};
        pid_t pid;
        REQUIRE(!posix_spawn(&pid, args[0], NULL, NULL, args, environ));
        int status;
        REQUIRE(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
        check_mark(s, test, true);
        printf("handoff VCS%u -> VECS0 %s id=%s %zu bytes PASS\n", test/2,
               test%2 ? "P010" : "NV12", id, IOSurfaceGetAllocSize(s));
        CFRelease(s);
    }
}
