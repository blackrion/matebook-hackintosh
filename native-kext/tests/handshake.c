// SPDX-License-Identifier: MIT
#include "../XeMTLDriver/XeTransport.h"
#include <stdio.h>
#include <dlfcn.h>
int main(int argc, char **argv) {
    if (argc != 2) return 64;
    void *bundle = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!bundle) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    const XeTransport *transport = dlsym(bundle, "XeIOAccelerator");
    if (!transport || !transport->handshake || !transport->exchange) return 1;
    XeIdentity id = {0};
    kern_return_t kr = transport->handshake(&id);
    printf("IOAccelerator 5/6/8 opened=%u queried=%u name=%.64s kr=%#x\n",
           id.opened, id.queried, id.name, kr);
    return kr != 0;
}
