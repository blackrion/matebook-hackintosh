// SPDX-License-Identifier: MIT
#pragma once
#include "IOAccel.h"
enum XeStage { XeHandshake, XeTimestamp, XeCopyStage, XeComputeStage, XeRenderStage };
typedef struct {
    uint32_t type, options;
    uint64_t reserved[3];
    uint32_t kind, flags;
    uint64_t client, va, span, storage[2], size, allocation, parent;
} XeNewResource;
typedef struct {
    uint64_t va, cpu, ro, rw, flags, resident, global, sys, vid, protection, span;
} XeResourceReply;
typedef struct {
    uint32_t words[XeMaxWords], count;
    uint8_t code[12288];
} XeWork;
typedef struct {
    XeIO io;
    __typeof__(&IOConnectAddClient) attach;
    kern_return_t (*wait)(mach_port_t,unsigned);
} XeNativeIO;
typedef struct {
    XeIdentity identity;
    unsigned checked, expected;
} XeResult;
typedef struct {
    unsigned version;
    int (*compile)(enum XeStage,XeWork *);
    kern_return_t (*run)(io_service_t,enum XeStage,const XeWork *,XeResult *);
} XeNativeAPI;
const XeNativeAPI *xeNativeAccel(void);
// Separate diagnostics keep the v1 result and function table ABI intact.
typedef struct {
    unsigned index;
    mach_msg_id_t messageID;
    mach_msg_size_t messageSize, headerSize;
    uint32_t headerType;
    IOReturn result;
    uint64_t ref, arg0, arg1, arg6;
} XeWaitTrace;
typedef struct {
    const char *step;
    unsigned index, id;
    uint64_t va, returnedVA;
    size_t replyLength;
    XeWaitTrace wait;
} XeNativeTrace;
const XeNativeTrace *xeNativeLastTraceV2(void);
const XeNativeTrace *xeNativeLastTrace(void);
kern_return_t xeNativeWait(mach_port_t,unsigned);
kern_return_t xeNativeRun(io_service_t,enum XeStage,const XeWork *,XeResult *);
kern_return_t xeNativeTransaction(const XeNativeIO *,io_service_t,enum XeStage,const XeWork *,XeResult *,mach_port_t);
