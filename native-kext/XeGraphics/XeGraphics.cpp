// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "Gate.hpp"
#include "../XeMTLDriver/Segment.h"
#include "hw/Device.hpp"
#include "core/Backing.hpp"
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
        if (type == 8 && selector == 1 && (args->structureInputDescriptor || \
            !xeValidSubmit(args->structureInput, args->structureInputSize, 0, 0))) return kIOReturnBadArgument; \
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
    xe::Device device;
    xe::Graphics *engine = nullptr;
    xe::Boot boot{};
    using Exchange = bool (*)(xe::GuCTransport &);
    Exchange exchange = nullptr;
public:
    // Called only by the kernel GGTT owner after reset and WOPCM setup.
    bool prepareBoot(const xe::Boot &, Exchange, xe::Events,
                     decltype(xe::KernelMemory::pin), decltype(xe::KernelMemory::unpin));
    IOWorkLoop *getWorkLoop() const override { return IOService::getWorkLoop(); }
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || engine || !exchange || !boot.css) return false;
        device.memory.provider = p;
        auto &owner = device.owner;
        if (owner.acquire(device.memory.allocator(), boot)) {
            engine = new xe::Graphics(owner.io);
            if (engine && engine->start(owner.boot) &&
                device.listen(this, [](OSObject *obj, IOInterruptEventSource *, int) {
                    auto g = static_cast<XeGraphics *>(obj);
                    auto &d = g->device;
                    xe::interrupt(d.owner.io, *g->engine, *d.owner.space, d.events);
                }) && IOGraphicsAccelerator2::start(p)) return true;
        }
        teardownDevice(nullptr);
        return false;
    }
    void stop(IOService *p) override {
        device.disconnect();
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
bool XeGraphics::prepareBoot(const xe::Boot &image, Exchange transport, xe::Events events,
                             decltype(xe::KernelMemory::pin) pin, decltype(xe::KernelMemory::unpin) unpin) {
    if (!XE_ALLOW_LIVE_HW_START || engine || boot.css || !image.css || !transport) return false;
    if (!pin || !unpin || !events.stamp || !events.wake || !events.display) return false;
    device.events = events;
    device.memory.context = events.ctx;
    device.memory.pin = pin;
    device.memory.unpin = unpin;
    boot = image;
    exchange = transport;
    return true;
}
bool XeGraphics::configureDevice(IOPCIDevice *) {
    return engine && exchange && exchange(engine->guc) && engine->ready();
}
void XeGraphics::teardownDevice(IOPCIDevice *) {
    device.disconnect();
    if (engine) engine->stop();
    delete engine;
    engine = nullptr;
    boot = {};
    exchange = nullptr;
    device.owner.release();
    device.events = {};
    device.memory.provider = nullptr;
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
// ICL 25G342 slot adapters only. Unsupported paging/aperture operations
// must never publish a mapping. Family2 owns initialize/prepare/complete.
class IOSurface {
public:
    IOMemoryDescriptor *getMemoryDescriptor() const;
};
class XeAccelResource final : public IOAccelResource2 {
    OSDeclareDefaultStructors(XeAccelResource)
public:
    bool bindSurface(const IOSurface *, xe::Backing &, xe::AddressSpace &, uint64_t, unsigned, uint32_t &);
    unsigned rebuildPagingBuffer();
    unsigned getLevelOffset(unsigned char, unsigned char, int *);
    unsigned getBackingLevelOffset(unsigned char, unsigned char, int *);
    void calculateIOSurfaceDeviceCacheVRAMBytes(unsigned long long *, unsigned long long *);
    unsigned addToAperture();
    void removeFromAperture();
    IOMemoryDescriptor *getApertureMemoryDescriptor(unsigned long long *);
};
OSDefineMetaClassAndStructors(XeAccelResource, IOAccelResource2)
// Family2 0x243cf / IOSurface 0xa63c. Caller holds a validated surface
// reference. Retain its borrowed descriptor across GPU access.
bool XeAccelResource::bindSurface(const IOSurface *surface, xe::Backing &binding, xe::AddressSpace &space,
                                  uint64_t va, unsigned bytes, uint32_t &id) {
    if (!XE_ALLOW_LIVE_HW_START || !surface) return false;
    return binding.bind(space, va, bytes, surface->getMemoryDescriptor(),
        [](void *ptr, unsigned length) -> uint64_t {
            auto d = static_cast<IOMemoryDescriptor *>(ptr);
            if (d->getLength() < length || d->prepare() != kIOReturnSuccess) return 0;
            IOByteCount span = 0;
            auto pa = d->getPhysicalSegment(0, &span);
            if (!pa || span < length) { d->complete(); return 0; }
            d->retain();
            return pa;
        }, [](void *ptr) {
            auto d = static_cast<IOMemoryDescriptor *>(ptr);
            d->complete();
            d->release();
        }, id);
}
unsigned XeAccelResource::rebuildPagingBuffer() { return 0; }
unsigned XeAccelResource::getLevelOffset(unsigned char, unsigned char, int *n) {
    if (n) *n = 0;
    return 0;
}
unsigned XeAccelResource::getBackingLevelOffset(unsigned char a, unsigned char b, int *n) {
    return getLevelOffset(a, b, n);
}
void XeAccelResource::calculateIOSurfaceDeviceCacheVRAMBytes(unsigned long long *a, unsigned long long *b) {
    if (a) *a = 0;
    if (b) *b = 0;
}
unsigned XeAccelResource::addToAperture() { return 0; }
void XeAccelResource::removeFromAperture() {}
IOMemoryDescriptor *XeAccelResource::getApertureMemoryDescriptor(unsigned long long *offset) {
    if (offset) *offset = 0;
    return nullptr;
}
void *XeGraphics::newResource() { return XE_ALLOW_LIVE_HW_START ? new XeAccelResource : nullptr; }
void *XeGraphics::newMemoryMap() { return nullptr; }
static_assert(sizeof(XeGraphics) == sizeof(IOGraphicsAccelerator2) + sizeof(xe::Device) + 40);
OSDefineMetaClassAndStructors(XeGraphics, IOGraphicsAccelerator2)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeGraphics, "0.1.0", nullptr, nullptr)
}
