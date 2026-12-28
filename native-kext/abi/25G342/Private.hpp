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
    UInt64 getMaxSingleSysMemorySize(); // exported, direct nonvirtual call
    using IOService::newUserClient;
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) override;
};
static_assert(sizeof(IOGraphicsAccelerator2) == 0xdd8); // Family2 0x3a283

class AppleGraphicsDeviceControl : public IOService {
    OSDeclareAbstractStructors(AppleGraphicsDeviceControl)
    unsigned char opaque[0x110 - sizeof(IOService)];
public:
    bool start(IOService *) override;
    void stop(IOService *) override;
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

class IOAccelShared2;
class IOAccelSegmentResourceListHeader;
class IOAccelDeviceShmem;
class IOAccelSegmentResourceList : public OSObject {
    OSDeclareDefaultStructors(IOAccelSegmentResourceList)
    unsigned char opaque[0x58 - sizeof(OSObject)];
public:
    bool initWithSharedResourceList(IOAccelShared2 *, const IOAccelSegmentResourceListHeader *,
                                    IOAccelDeviceShmem *);
};
static_assert(sizeof(IOAccelSegmentResourceList)==0x58); // Family2 0x3389b
class IOAccelNewResourceArgs;
class IOAccelResource2 : public OSObject {
    OSDeclareAbstractStructors(IOAccelResource2)
    unsigned char opaque[0x180 - sizeof(OSObject)];
public:
    using OSObject::init;
    bool init(IOGraphicsAccelerator2 *, IOAccelShared2 *, unsigned);
    bool map();
    bool allocMemory(IOAccelShared2 *);
    bool initialize(IOAccelNewResourceArgs *, unsigned long long);
    bool prepare();
    void complete();
    void free() override;
};
static_assert(sizeof(IOAccelResource2) == 0x180);

class IOAccelDisplayMachine : public IOService {
    OSDeclareAbstractStructors(IOAccelDisplayMachine)
    unsigned char opaque[0x178 - sizeof(IOService)];
public:
    using IOService::start;
    bool start(IOPCIDevice *);
};
class IOFramebuffer;
class IOAccelDisplayPipeTransaction2;
class IOAccelEvent;
class IOAccelDisplayPipe : public IOService {
    OSDeclareAbstractStructors(IOAccelDisplayPipe)
    unsigned char opaque[0x318 - sizeof(IOService)];
public:
    using IOService::init;
    IOReturn submitTransaction(IOAccelDisplayPipeTransaction2 *);
    void signalTransactionInterrupt(void *);
    void signal_event_interrupt();
    bool init(IOGraphicsAccelerator2 *, IOAccelDisplayMachine *, IOFramebuffer *, unsigned);
    void free() override;
};
static_assert(sizeof(IOAccelDisplayPipe) == 0x318 && sizeof(IOAccelDisplayMachine) == 0x178);

class IOAccelMemory : public OSObject {
    OSDeclareAbstractStructors(IOAccelMemory)
    unsigned char opaque[0xb0 - sizeof(OSObject)];
};
class IOAccelSysMemory : public IOAccelMemory {
    OSDeclareAbstractStructors(IOAccelSysMemory)
    unsigned char opaque[0x198 - sizeof(IOAccelMemory)];
public:
    static IOAccelSysMemory *withMemoryDescriptor(IOGraphicsAccelerator2 *,IOAccelResource2 *,IOMemoryDescriptor *);
};
class IOAccelMemoryMap : public OSObject {
    OSDeclareAbstractStructors(IOAccelMemoryMap)
    unsigned char opaque[0x118 - sizeof(OSObject)];
public:
    unsigned long long getGPUVirtualAddress();
};
static_assert(sizeof(IOAccelMemory) == 0xb0 && sizeof(IOAccelSysMemory) == 0x198 &&
              sizeof(IOAccelMemoryMap) == 0x118);

class IOAccelEventMachine2 : public OSObject {
    OSDeclareAbstractStructors(IOAccelEventMachine2)
    unsigned char opaque[0xf0 - sizeof(OSObject)];
public:
    void setStampBaseAddress(volatile unsigned *);
    void signalStamp(int, unsigned);
};
class IOAccelEventMachineFast2 : public IOAccelEventMachine2 {
    OSDeclareAbstractStructors(IOAccelEventMachineFast2)
    unsigned char storage[0xd30 - sizeof(IOAccelEventMachine2)];
public:
    unsigned getStamp(int);
    void incrementStamp(int);
    void setEventStamp(int,IOAccelEvent *);
    void logCommandSubmission(int);
    using OSObject::init;
    void free() override;
    bool init(IOGraphicsAccelerator2 *, unsigned, int);
};
class IORangeAllocator;
class IOAccelTask : public OSObject {
    OSDeclareAbstractStructors(IOAccelTask)
    unsigned char opaque[0x258 - sizeof(OSObject)];
public:
    using OSObject::init;
    bool init(IOGraphicsAccelerator2 *, unsigned, IORangeAllocator **);
};
static_assert(sizeof(IOAccelEventMachine2)==0xf0 && sizeof(IOAccelEventMachineFast2)==0xd30 &&
              sizeof(IOAccelTask)==0x258);
