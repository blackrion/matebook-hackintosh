// SPDX-License-Identifier: MIT
#include "../XeMTLDriver/IOAccel.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned fail, calls, closed, deleted, malformed;
static char trace[32];
static uint32_t input, output;
static XeSubmitArgs commands = {0,1,{123,124,{0,0}}};
static kern_return_t step(char c) {
    trace[calls++] = c;
    return calls == fail ? kIOReturnTimeout : 0;
}
static kern_return_t openPort(io_service_t s, task_port_t task, uint32_t type, io_connect_t *out) {
    assert(s == 99 && task == mach_task_self() && type == (unsigned)("568"[calls]-'0'));
    *out = malformed == 1 ? 0 : type;
    return step('0'+type);
}
static kern_return_t closePort(io_connect_t port) {
    ++closed;
    return step(port == 8 ? 'q' : port == 6 ? 's' : 'd');
}
static kern_return_t method(mach_port_t port, uint32_t sel, const uint64_t *in, uint32_t n,
                            const void *data, size_t len, uint64_t *out, uint32_t *count,
                            void *reply, size_t *bytes) {
    assert(!out && !count);
    if (port == 6 && sel == 7) {
        assert(n == 1 && *in == 4096 && *bytes == sizeof(XeShmem));
        *(XeShmem *)reply = (XeShmem){calls == 5 ? 0x1000 : 0x2000,4096,calls == 5 ? 123 : 124};
        if (malformed == 5) --*bytes;
        return step('M');
    }
    if (port == 6 && sel == 8) {
        assert(n == 1 && (*in == 123 || *in == 124));
        return step('X');
    }
    if (port == 6 && sel == 1) {
        assert(in && *in == 42 && n == 1 && !data && !len && !reply && !bytes);
        ++deleted;
        return step('D');
    }
    assert(!in && !n);
    if (port == 5) {
        assert(sel < 2 && !data && !len && reply && *bytes == 64);
        if (malformed == 2) --*bytes;
        return step(sel ? 'N' : 'C');
    }
    if (port == 6) {
        assert(!sel && data == &input && len == 4 && reply == &output && *bytes == 4);
        if (malformed == 3) ++*bytes;
        output = 42;
        return step('A');
    }
    assert(port == 8 && sel == 1 && data == &commands && len == sizeof(commands) && !reply && !bytes);
    return step('S');
}
static kern_return_t decode(void *ctx, const void *reply, size_t len, uint32_t *handle,
                            const void **cmd, size_t *bytes) {
    assert(!ctx && reply == &output && len == 4);
    *handle = output;
    *cmd = malformed == 4 ? NULL : &commands;
    *bytes = sizeof(commands);
    return step('P');
}
static kern_return_t waitDone(void *ctx, io_connect_t port, uint32_t ms) {
    assert(!ctx && port == 8 && ms == 50);
    return step('W');
}
static kern_return_t notify(mach_port_t port, uint32_t sel, mach_port_t wake, uint64_t *ref,
                             uint32_t refs, const uint64_t *in, uint32_t n, uint64_t *out, uint32_t *count) {
    assert(port == 8 && !sel && wake == 31 && refs == 1 && *ref == 9 && !in && !n && !out && !count);
    return step('T');
}

int main(void) {
    XeIO io = {openPort, method, closePort, NULL};
    XeIdentity id;
    XePacket p = {&input,4,&output,4,NULL,decode,waitDone,50,NULL};
    const char *order = "568CNAPSWqDsd";
    for (fail = 0; fail <= strlen(order); ++fail) {
        calls = closed = deleted = 0;
        memset(trace, 0, sizeof(trace));
        assert(xeTransaction(&io,99,&id,&p) == (fail ? kIOReturnTimeout : 0));
        assert(closed == (fail && fail <= 3 ? fail-1 : 3));
        assert(deleted == (!fail || fail >= 7));
        if (!fail) assert(!strcmp(trace, order));
        else assert(!strncmp(trace, order, fail));
        if (fail >= 7 && fail <= 9) assert(!strcmp(trace+fail,"qDsd"));
    }
    fail = 0;
    for (malformed = 1; malformed <= 4; ++malformed) {
        calls = deleted = closed = 0;
        assert(xeTransaction(&io,99,&id,&p));
        assert(closed == (malformed == 1 ? 0 : 3) && deleted == (malformed == 4));
    }
    calls = malformed = 0;
    memset(trace, 0, sizeof(trace));
    assert(!xeTransaction(&io,99,&id,NULL) && !strcmp(trace,"568CNqsd"));
    XeChannel channel = {.wake=31, .reference=9};
    p.channel = &channel;
    io.notify = notify;
    for (fail = 6; fail <= 18; ++fail) {
        calls = closed = 0;
        memset(trace, 0, sizeof(trace));
        assert(xeTransaction(&io,99,&id,&p) == kIOReturnTimeout);
        if (fail <= 8)
            assert(!strcmp(trace, fail == 6 ? "568CNMqsd" : fail == 7 ? "568CNMMqXsd" : "568CNMMTqXXsd"));
        else if (fail == 9) assert(!strcmp(trace, "568CNMMTAqXXsd"));
        else assert(!strcmp(trace + calls-6, "qDXXsd"));
        assert(!channel.second.id);
        assert(!channel.memory.address && closed == 3);
    }
    calls = closed = fail = 0;
    malformed = 5;
    assert(xeTransaction(&io,99,&id,&p) == kIOReturnBadArgument && closed == 3);
    assert(!channel.memory.id);
    p.timeoutMS = 0;
    assert(xeTransaction(&io,99,&id,&p) == kIOReturnBadArgument);
    puts("IOAccel: handshake, submit, 26 failure sites, malformed replies and timeout cleanup passed");
}
