// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/graphics/IOAccelerator.h>

// x86_64 MetaClass C1: movl $classSize,%ecx immediately before
// OSMetaClass C2. Opaque storage only. Only redeclare verified SDK overrides.
// The offline build completes inherited slots from KDK relocations.
static_assert(sizeof(IOAccelerator) == 0x88); // IOGraphicsFamily C2 0x24c3f
class IOGraphicsAccelerator2 : public IOAccelerator {
    OSDeclareAbstractStructors(IOGraphicsAccelerator2)
    unsigned char opaque[0xdd8 - sizeof(IOAccelerator)];
public:
    bool start(IOService *) override;
    void stop(IOService *) override;
    using IOService::newUserClient;
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) override;
};
static_assert(sizeof(IOGraphicsAccelerator2) == 0xdd8); // Family2 0x3a283

class AppleGraphicsDeviceControl : public IOService {
    OSDeclareAbstractStructors(AppleGraphicsDeviceControl)
    unsigned char opaque[0x110 - sizeof(IOService)];
};
static_assert(sizeof(AppleGraphicsDeviceControl) == 0x110); // AGDC 0xe0f

#include <IOKit/IOUserClient.h>
class IOAccelConfig;
class IOPCIDevice;

// Opaque extents include the SDK base. The queue's immediate base is
// IOAccelSubmitter2, not IOUserClient.
#define XE_OPAQUE(name, parent, bytes) \
    class name : public parent { \
        OSDeclareAbstractStructors(name) \
        unsigned char opaque[bytes - sizeof(parent)]; \
    public: \
        bool start(IOService *) override; \
        void stop(IOService *) override; \
        IOReturn externalMethod(UInt32, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) override; \
    }; \
    static_assert(sizeof(name) == bytes)
XE_OPAQUE(IOAccelDevice2, IOUserClient, 0x188);
XE_OPAQUE(IOAccelSharedUserClient2, IOUserClient, 0x168);
XE_OPAQUE(IOAccelSubmitter2, IOUserClient, 0x568);
XE_OPAQUE(IOAccelCommandQueue, IOAccelSubmitter2, 0x6a8);
#undef XE_OPAQUE

class IOAccelResource2 : public OSObject {
    OSDeclareAbstractStructors(IOAccelResource2)
    unsigned char opaque[0x180 - sizeof(OSObject)];
};
static_assert(sizeof(IOAccelResource2) == 0x180);
