// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/IOKitLib.h>

// Family2 0x2cde2 -> 0x2a23e. Valid only during decode/submit/wait.
typedef struct {
    uint64_t address;
    uint32_t bytes, id;
} XeShmem;

typedef struct {
    mach_port_t wake;
    uint64_t reference;
    XeShmem memory, second;
} XeChannel;

// One synchronous transaction. The packet owner supplies the device-specific
// variable-length resource and submit structures, and owns completion storage.
// decode must publish a valid handle even if later packet preparation fails.
typedef struct {
    const void *create;
    size_t createSize;
    void *reply;
    size_t capacity;
    void *context;
    kern_return_t (*decode)(void *, const void *, size_t, uint32_t *, const void **, size_t *);
    kern_return_t (*wait)(void *, io_connect_t, uint32_t timeoutMS);
    uint32_t timeoutMS;
    XeChannel *channel;
} XePacket;

typedef struct {
    unsigned char config[64], name[64];
    unsigned opened, queried;
} XeIdentity;

typedef struct {
    kern_return_t (*open)(io_service_t, task_port_t, uint32_t, io_connect_t *);
    __typeof__(&IOConnectCallMethod) call;
    __typeof__(&IOServiceClose) close;
    __typeof__(&IOConnectCallAsyncScalarMethod) notify;
} XeIO;

kern_return_t xeTransaction(const XeIO *, io_service_t, XeIdentity *, const XePacket *);
kern_return_t xeHandshake(XeIdentity *);
kern_return_t xeExchange(const XePacket *);

#include "Segment.h"
kern_return_t xeEncodeSegment(uint32_t, XeSegment *);
kern_return_t xeEncodeSubmit(const XeChannel *, const XeSegment *, XeSubmitArgs *);
kern_return_t xeEncodeBatch(const XeChannel *, const uint32_t *, unsigned, XeSubmitArgs *);
kern_return_t xeEncodeInline(const XeChannel *, const uint32_t *, unsigned, XeSubmitArgs *,
                             unsigned, const uint32_t *, unsigned);
