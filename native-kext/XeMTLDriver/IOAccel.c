// SPDX-License-Identifier: MIT
#include "IOAccel.h"

// 25G342 IOAcceleratorFamily2: Device 0x6fbb0 (two 64-byte
// struct outputs), Shared 0x77cb0/0x780a0, Queue 0x7c770.
// Queue 1 returns no fence. A successful call only means accepted.
kern_return_t xeTransaction(const XeIO *io, io_service_t service, XeIdentity *id, const XePacket *p) {
    if (!io || !io->open || !io->call || !io->close || !service || !id ||
        (p && (!p->create || !p->createSize || !p->reply || !p->capacity ||
               !p->decode || !p->wait || !p->timeoutMS))) return kIOReturnBadArgument;
    *id = (XeIdentity){0};
    const unsigned types[] = {5, 6, 8};
    io_connect_t ports[3] = {0};
    kern_return_t kr = 0;
    uint32_t handle = 0;
    for (unsigned i = 0; i < 3; ++i) {
        io_connect_t port = 0;
        kr = io->open(service, mach_task_self(), types[i], &port);
        if (kr) break;
        if (!MACH_PORT_VALID(port)) { kr = kIOReturnNotOpen; break; }
        ports[i] = port;
        ++id->opened;
    }
    for (unsigned i = 0; !kr && i < 2; ++i) {
        size_t len = sizeof(id->config);
        kr = io->call(ports[0], i, NULL, 0, NULL, 0, NULL, NULL,
                      i ? id->name : id->config, &len);
        if (!kr && len != sizeof(id->config)) kr = kIOReturnBadArgument;
        if (!kr) ++id->queried;
    }
    if (!kr && p) {
        size_t len = p->capacity, bytes = 0;
        const void *commands = NULL;
        kr = io->call(ports[1], 0, NULL, 0, p->create, p->createSize, NULL, NULL, p->reply, &len);
        if (!kr && (!len || len > p->capacity)) kr = kIOReturnOverrun;
        if (!kr) kr = p->decode(p->context, p->reply, len, &handle, &commands, &bytes);
        if (!kr && (!handle || !commands || !bytes)) kr = kIOReturnBadArgument;
        if (!kr) kr = io->call(ports[2], 1, NULL, 0, commands, bytes, NULL, NULL, NULL, NULL);
        if (!kr) kr = p->wait(p->context, ports[2], p->timeoutMS);
    }
    // Close the queue before dropping the shared reference, including
    // timeout. Shared close also owns any undecodable creation result.
    unsigned i = id->opened;
    while (i) {
        io_connect_t port = ports[--i];
        if (i == 1 && handle) {
            uint64_t scalar = handle;
            kern_return_t err = io->call(port, 1, &scalar, 1, NULL, 0, NULL, NULL, NULL, NULL);
            if (!kr) kr = err;
        }
        kern_return_t err = io->close(port);
        if (!kr) kr = err;
    }
    return kr;
}

static kern_return_t run(XeIdentity *id, const XePacket *p) {
    static const XeIO io = {IOServiceOpen, IOConnectCallMethod, IOServiceClose};
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault,
        IOServiceMatching(p ? "XeGraphics" : "IOAccelerator"));
    if (!service) return kIOReturnNotFound;
    kern_return_t kr = IOObjectConformsTo(service, "IOAccelerator")
        ? xeTransaction(&io, service, id, p) : kIOReturnUnsupported;
    IOObjectRelease(service);
    return kr;
}

kern_return_t xeHandshake(XeIdentity *id) { return run(id, NULL); }
kern_return_t xeExchange(const XePacket *p) {
    XeIdentity id;
    return p ? run(&id, p) : kIOReturnBadArgument;
}
