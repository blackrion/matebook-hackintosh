// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "core/Clients.hpp"
#include <mach/kmod.h>

// No wire layout has been approved. Distinguish unknown selectors from
// recognized requests on a service which deliberately cannot start.
#define XE_EXTERNAL(type) \
    IOReturn externalMethod(UInt32 selector, IOExternalMethodArguments *, \
                            IOExternalMethodDispatch *, OSObject *, void *) override { \
        return xe::route(type, selector) == xe::Method::Unknown ? \
            kIOReturnUnsupported : kIOReturnNotReady; \
    }

#define XE_CLIENT(name, parent, type) \
    class name final : public parent { \
        OSDeclareDefaultStructors(name) \
    public: \
        XE_EXTERNAL(type) \
        bool start(IOService *) override { return false; } \
        void stop(IOService *) override {} \
    }; \
    static_assert(sizeof(name) == sizeof(parent)); \
    OSDefineMetaClassAndStructors(name, parent)
XE_CLIENT(XeAccelDevice, IOAccelDevice2, 5)
XE_CLIENT(XeAccelSharedUserClient, IOAccelSharedUserClient2, 6)
#undef XE_CLIENT

class XeAccelCommandQueue final : public IOAccelCommandQueue {
    OSDeclareDefaultStructors(XeAccelCommandQueue)
public:
    XE_EXTERNAL(8)
    bool start(IOService *) override { return false; }
    void stop(IOService *) override {}
    void *getOwningTask() const;
    void *getGPUTask() const;
    int getOwningTaskPid() const;
    void affectedByHardwareReset(bool, unsigned int);
    bool shouldHardwareCommandNooped();
    bool canSubmitCommandBuffer();
    void pauseSubmitCommandBuffer();
};
#undef XE_EXTERNAL
static_assert(sizeof(XeAccelCommandQueue) == sizeof(IOAccelCommandQueue));
OSDefineMetaClassAndStructors(XeAccelCommandQueue, IOAccelCommandQueue)
void *XeAccelCommandQueue::getOwningTask() const { return nullptr; }
void *XeAccelCommandQueue::getGPUTask() const { return nullptr; }
int XeAccelCommandQueue::getOwningTaskPid() const { return 0; }
void XeAccelCommandQueue::affectedByHardwareReset(bool, unsigned int) {}
bool XeAccelCommandQueue::shouldHardwareCommandNooped() { return true; }
bool XeAccelCommandQueue::canSubmitCommandBuffer() { return false; }
void XeAccelCommandQueue::pauseSubmitCommandBuffer() {}

// These are x86_64 slot adapters, installed by verify.py. They are not
// declarations of Apple's private C++ return types. Opaque pointer results
// are never dereferenced. Only the three offline client factories allocate.
class XeGraphics final : public IOGraphicsAccelerator2 {
    OSDeclareDefaultStructors(XeGraphics)
public:
    IOWorkLoop *getWorkLoop() const override { return nullptr; }
    bool start(IOService *) override { return false; }
    void stop(IOService *) override {}
    using IOService::newUserClient;
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **client) override {
        if (client) *client = nullptr;
        return kIOReturnUnsupported;
    }
    UInt32 tmpTotalVRAM();
    UInt64 totalTextureMemory();
    void *getStampMemory(unsigned int *);
    void populateAccelConfig(IOAccelConfig *);
    bool configureDevice(IOPCIDevice *);
    void teardownDevice(IOPCIDevice *);
    XeAccelDevice *newDevice();
    XeAccelSharedUserClient *newSharedUserClient();
    XeAccelCommandQueue *newCommandQueue();
    void *newEventMachine();
    void *createUserGPUTask();
    void *createKernelGPUTask();
    void *newDisplayMachine();
    void *newGLContext();
    void *newCLContext();
    void *newSurface();
    void *new2DContext();
    void *newVideoContext();
    void *newSysMemory();
    void *newVidMemory();
    void *newResource();
    void *newMemoryMap();
};
UInt32 XeGraphics::tmpTotalVRAM() { return 0; }
UInt64 XeGraphics::totalTextureMemory() { return 0; }
void *XeGraphics::getStampMemory(unsigned int *offset) {
    if (offset) *offset = 0;
    return nullptr;
}
void XeGraphics::populateAccelConfig(IOAccelConfig *) {}
bool XeGraphics::configureDevice(IOPCIDevice *) { return false; }
void XeGraphics::teardownDevice(IOPCIDevice *) {}
XeAccelDevice *XeGraphics::newDevice() { return new XeAccelDevice; }
XeAccelSharedUserClient *XeGraphics::newSharedUserClient() { return new XeAccelSharedUserClient; }
XeAccelCommandQueue *XeGraphics::newCommandQueue() { return new XeAccelCommandQueue; }
void *XeGraphics::newEventMachine() { return nullptr; }
void *XeGraphics::createUserGPUTask() { return nullptr; }
void *XeGraphics::createKernelGPUTask() { return nullptr; }
void *XeGraphics::newDisplayMachine() { return nullptr; }
void *XeGraphics::newGLContext() { return nullptr; }
void *XeGraphics::newCLContext() { return nullptr; }
void *XeGraphics::newSurface() { return nullptr; }
void *XeGraphics::new2DContext() { return nullptr; }
void *XeGraphics::newVideoContext() { return nullptr; }
void *XeGraphics::newSysMemory() { return nullptr; }
void *XeGraphics::newVidMemory() { return nullptr; }
void *XeGraphics::newResource() { return nullptr; }
void *XeGraphics::newMemoryMap() { return nullptr; }
static_assert(sizeof(XeGraphics) == sizeof(IOGraphicsAccelerator2));
OSDefineMetaClassAndStructors(XeGraphics, IOGraphicsAccelerator2)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeGraphics, "0.1.0", nullptr, nullptr)
}
