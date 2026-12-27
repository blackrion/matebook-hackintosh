// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "Gate.hpp"
#include "core/Lifecycle.hpp"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <mach/kmod.h>
#include <IOKit/IOLib.h>

inline void *operator new(size_t, void *p) noexcept { return p; }

// Keep the Family2 wire ABI, task checks, asynchronous wake port and
// close/death handling in the owning superclass. Never accept a user PA.
#define XE_EXTERNAL(parent, type) \
    IOReturn externalMethod(UInt32 selector, IOExternalMethodArguments *args, \
                            IOExternalMethodDispatch *dispatch, OSObject *target, void *ref) override { \
        if (!xe::implemented(type, selector)) return kIOReturnUnsupported; \
        if (!XE_ALLOW_LIVE_HW_START || isInactive()) return kIOReturnNotReady; \
        if (!args || args->scalarOutputCount || !xe::accepts(xe::route(type, selector), \
            args->scalarInputCount, args->structureInputDescriptor ? 1 : args->structureInputSize, \
            args->structureOutputDescriptor ? args->structureOutputDescriptorSize : args->structureOutputSize, \
            args->asyncWakePort != nullptr)) return kIOReturnBadArgument; \
        return parent::externalMethod(selector, args, dispatch, target, ref); \
    }

class XeAccelDevice final : public IOAccelDevice2 {
    OSDeclareDefaultStructors(XeAccelDevice)
public:
    XE_EXTERNAL(IOAccelDevice2, 5)
    bool start(IOService *p) override { return XE_ALLOW_LIVE_HW_START && IOAccelDevice2::start(p); }
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOAccelDevice2::stop(p); }
};
OSDefineMetaClassAndStructors(XeAccelDevice, IOAccelDevice2)

class XeAccelSharedUserClient final : public IOAccelSharedUserClient2 {
    OSDeclareDefaultStructors(XeAccelSharedUserClient)
    IOBufferMemoryDescriptor *storage = nullptr;
    xe::PPGTT *tables = nullptr;
    void discard() {
        if (tables) tables->~PPGTT();
        if (storage) storage->release();
        storage = nullptr;
        tables = nullptr;
    }
public:
    XE_EXTERNAL(IOAccelSharedUserClient2, 6)
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || storage) return false;
        storage = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous, sizeof(xe::PPGTT), 0xfffffffff000ULL);
        if (!storage) return false;
        IOByteCount length = 0;
        auto root = storage->getPhysicalSegment(0, &length);
        void *memory = storage->getBytesNoCopy();
        if (root && memory && length >= sizeof(xe::PPGTT)) {
            tables = new(memory) xe::PPGTT(root);
            if (tables->tables() && IOAccelSharedUserClient2::start(p)) return true;
        }
        discard();
        return false;
    }
    void stop(IOService *p) override {
        if (XE_ALLOW_LIVE_HW_START) IOAccelSharedUserClient2::stop(p);
        discard();
    }
};
OSDefineMetaClassAndStructors(XeAccelSharedUserClient, IOAccelSharedUserClient2)

class XeAccelCommandQueue final : public IOAccelCommandQueue {
    OSDeclareDefaultStructors(XeAccelCommandQueue)
public:
    XE_EXTERNAL(IOAccelCommandQueue, 8)
    bool start(IOService *p) override { return XE_ALLOW_LIVE_HW_START && IOAccelCommandQueue::start(p); }
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOAccelCommandQueue::stop(p); }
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
// Family2 25G342 0x4785a..0x478a1. Read only the three pinned fields.
// No layout assumption about the objects pointed to by the parent.
template<typename T> static T queueField(const void *queue, unsigned offset) {
    T value{};
    if (XE_ALLOW_LIVE_HW_START)
        __builtin_memcpy(&value, static_cast<const uint8_t *>(queue) + offset, sizeof(value));
    return value;
}
void *XeAccelCommandQueue::getOwningTask() const { return queueField<void *>(this, 0x570); }
void *XeAccelCommandQueue::getGPUTask() const { return queueField<void *>(this, 0x5b0); }
int XeAccelCommandQueue::getOwningTaskPid() const { return queueField<int>(this, 0x578); }
void XeAccelCommandQueue::affectedByHardwareReset(bool, unsigned int) {}
bool XeAccelCommandQueue::shouldHardwareCommandNooped() { return !canSubmitCommandBuffer(); }
bool XeAccelCommandQueue::canSubmitCommandBuffer() {
    return XE_ALLOW_LIVE_HW_START && !isInactive() && getOwningTask() && getGPUTask();
}
void XeAccelCommandQueue::pauseSubmitCommandBuffer() { if (XE_ALLOW_LIVE_HW_START) IOSleep(1); }

// These are x86_64 slot adapters, installed by verify.py. They are not
// declarations of Apple's private C++ return types. Opaque pointer results
// are never dereferenced. Only the three offline client factories allocate.
class XeGraphics final : public IOGraphicsAccelerator2 {
    OSDeclareDefaultStructors(XeGraphics)
    xe::Bar0 bar;
    xe::Graphics *engine = nullptr;
    xe::Boot boot{};
    using Exchange = bool (*)(xe::GuCTransport &);
    Exchange exchange = nullptr;
public:
    // Called only by the kernel GGTT owner after reset and WOPCM setup.
    bool prepareBoot(const xe::Boot &, Exchange);
    IOWorkLoop *getWorkLoop() const override { return IOService::getWorkLoop(); }
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || engine || !exchange || !boot.css) return false;
        xe::XeMMIO io{};
        if (!bar.attach(p, io)) return false;
        engine = new xe::Graphics(io);
        if (engine && engine->start(boot) && IOGraphicsAccelerator2::start(p)) return true;
        teardownDevice(nullptr);
        return false;
    }
    void stop(IOService *p) override {
        if (engine) IOGraphicsAccelerator2::stop(p);
        teardownDevice(nullptr);
    }
    using IOGraphicsAccelerator2::newUserClient;
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client) override {
        if (!client) return kIOReturnBadArgument;
        *client = nullptr;
        if (type != 5 && type != 6 && type != 8) return kIOReturnUnsupported;
        if (!XE_ALLOW_LIVE_HW_START || !engine || !engine->ready()) return kIOReturnNotReady;
        return IOGraphicsAccelerator2::newUserClient(task, security, type, client);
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
bool XeGraphics::prepareBoot(const xe::Boot &image, Exchange transport) {
    if (!XE_ALLOW_LIVE_HW_START || engine || boot.css || !image.css || !transport) return false;
    boot = image;
    exchange = transport;
    return true;
}
bool XeGraphics::configureDevice(IOPCIDevice *) {
    return engine && exchange && exchange(engine->guc) && engine->guc.receive() && engine->ready();
}
void XeGraphics::teardownDevice(IOPCIDevice *) {
    if (engine) engine->stop();
    delete engine;
    engine = nullptr;
    boot = {};
    exchange = nullptr;
    bar.detach();
}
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
static_assert(sizeof(XeGraphics) == sizeof(IOGraphicsAccelerator2) + 48);
OSDefineMetaClassAndStructors(XeGraphics, IOGraphicsAccelerator2)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeGraphics, "0.1.0", nullptr, nullptr)
}
