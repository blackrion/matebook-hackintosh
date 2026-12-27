// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/IOKitLib.h>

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
} XePacket;

typedef struct {
    unsigned char config[64], name[64];
    unsigned opened, queried;
} XeIdentity;

typedef struct {
    kern_return_t (*open)(io_service_t, task_port_t, uint32_t, io_connect_t *);
    __typeof__(&IOConnectCallMethod) call;
    __typeof__(&IOServiceClose) close;
} XeIO;

kern_return_t xeTransaction(const XeIO *, io_service_t, XeIdentity *, const XePacket *);
kern_return_t xeHandshake(XeIdentity *);
kern_return_t xeExchange(const XePacket *);
