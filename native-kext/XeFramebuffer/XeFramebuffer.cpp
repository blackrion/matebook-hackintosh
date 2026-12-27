// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "Gate.hpp"
#include "hw/VBlank.hpp"
#include <IOKit/graphics/IOFramebuffer.h>
#include <mach/kmod.h>

class XeFBClientControl final : public AppleGraphicsDeviceControl {
    OSDeclareDefaultStructors(XeFBClientControl)
public:
    bool start(IOService *p) override;
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOService::stop(p); }
    IOReturn vendor_doDeviceAttribute(unsigned int, unsigned long *, unsigned long,
                                      unsigned long *, unsigned long *, IOExternalMethodArguments *);
};
IOReturn XeFBClientControl::vendor_doDeviceAttribute(unsigned int, unsigned long *, unsigned long,
                                                     unsigned long *, unsigned long *, IOExternalMethodArguments *) {
    return kIOReturnUnsupported;
}
static_assert(sizeof(XeFBClientControl) == sizeof(AppleGraphicsDeviceControl));
OSDefineMetaClassAndStructors(XeFBClientControl, AppleGraphicsDeviceControl)

class IOAccelDisplayPipe;
class IOAccelEvent;
// Caller owns both objects until latch or cancellation. The exported
// base method is empty, so dispatch the verified *virtual* slot.
struct FamilyCompletion {
    IOAccelDisplayPipe *pipe;
    IOAccelEvent *event;
    static void signal(void *ctx, uint64_t) {
        auto &pair = *static_cast<FamilyCompletion *>(ctx);
        using Action = void (*)(IOAccelDisplayPipe *, IOAccelEvent *);
        const uint8_t *vtable;
        Action callback;
        __builtin_memcpy(&vtable, pair.pipe, sizeof(vtable));
        __builtin_memcpy(&callback, vtable + 0x8e0, sizeof(callback));
        callback(pair.pipe, pair.event);
    }
};

class XeFramebuffer final : public IOFramebuffer {
    OSDeclareDefaultStructors(XeFramebuffer)
    xe::Bar0 bar;
    xe::VBlank source;
    xe::XeMMIO registers{};
    xe::Transaction *pipe = nullptr;
    XeFBClientControl *control = nullptr;
    using Completion = void (*)(void *, uint64_t);
    Completion complete = nullptr;
    void *completionContext = nullptr;
    using Mode = xe::PanelMode;
    void unwind() {
        source = {};
        registers = {};
        complete = nullptr;
        completionContext = nullptr;
        if (control) control->release();
        control = nullptr;
        delete pipe;
        pipe = nullptr;
        bar.detach();
    }
public:
    bool start(IOService *p) override {
        if (!XE_ALLOW_LIVE_HW_START || pipe) return false;
        xe::XeMMIO io{};
        if (!bar.attach(p, io)) return false;
        registers = io;
        pipe = new xe::Transaction(io, this, [](void *ctx, uint64_t fence) {
            static_cast<XeFramebuffer *>(ctx)->signalTransactionComplete(fence);
        });
        control = new XeFBClientControl;
        if (pipe && control && control->init() && IOFramebuffer::start(p)) {
            if (control->attach(this)) {
                if (control->start(this)) return true;
                control->detach(this);
            }
            IOFramebuffer::stop(p);
        }
        unwind();
        return false;
    }
    void stop(IOService *p) override {
        if (!pipe) return;
        control->stop(this);
        control->detach(this);
        IOFramebuffer::stop(p);
        unwind();
    }
    xe::Transaction *transactions() const { return pipe; }
    // Serialized by the display owner with producer and IRQ callbacks.
    bool submitTransaction(uint64_t fence, uint32_t ggtt, uint64_t guard, Completion, void *);
    bool submitFamily(uint64_t, uint32_t, uint64_t, FamilyCompletion &);
    bool produced(uint64_t fence, uint64_t ns);
    xe::Panel::Result displayIRQ(uint32_t master, uint64_t ns, bool expired);
    void signalTransactionComplete(uint64_t fence) {
        auto callback = complete;
        auto ctx = completionContext;
        complete = nullptr;
        completionContext = nullptr;
        if (callback) callback(ctx, fence);
    }
    IODeviceMemory *getApertureRange(IOPixelAperture) override { return nullptr; }
    const char *getPixelFormats() override { return "--BBBBBBBBBBGGGGGGGGGGRRRRRRRRRR\0"; }
    IOItemCount getDisplayModeCount() override { return 1; }
    IOReturn getDisplayModes(IODisplayModeID *out) override {
        if (!out) return kIOReturnBadArgument;
        out[0] = 1;
        return kIOReturnSuccess;
    }
    IOReturn getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *out) override {
        if (!out || id != 1) return kIOReturnBadArgument;
        *out = {};
        out->nominalWidth = Mode::width;
        out->nominalHeight = Mode::height;
        out->refreshRate = (Mode::clockHz << 16) / (Mode::hTotal * Mode::vTotal);
        return kIOReturnSuccess;
    }
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID id, IOIndex depth) override {
        return id == 1 && !depth ? 1 : 0;
    }
    IOReturn getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture aperture,
                                 IOPixelInformation *out) override {
        if (!out || id != 1 || depth || aperture != kIOFBSystemAperture) return kIOReturnBadArgument;
        *out = {};
        out->activeWidth = Mode::width;
        out->activeHeight = Mode::height;
        out->bytesPerRow = Mode{}.pitch;
        out->bytesPerPlane = out->bytesPerRow * Mode::height;
        out->pixelType = kIORGBDirectPixels;
        out->bitsPerPixel = 32;
        out->componentCount = 3;
        out->bitsPerComponent = 10;
        for (unsigned i = 0; i < 3; ++i) out->componentMasks[i] = 1023u << (10*i);
        __builtin_memcpy(out->pixelFormat, getPixelFormats(), 33);
        return kIOReturnSuccess;
    }
    IOReturn getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth) override {
        if (!id || !depth || !pipe) return kIOReturnNotReady;
        *id = 1;
        *depth = 0;
        return kIOReturnSuccess;
    }
};
static_assert(sizeof(IOFramebuffer) == 0x1d0);
static_assert(sizeof(XeFramebuffer) == sizeof(IOFramebuffer) + 88);
OSDefineMetaClassAndStructors(XeFramebuffer, IOFramebuffer)

bool XeFramebuffer::submitTransaction(uint64_t fence, uint32_t ggtt, uint64_t guard,
                                      Completion callback, void *ctx) {
    if (!pipe || !callback || complete || !pipe->submitTransaction(fence, ggtt, guard)) return false;
    complete = callback;
    completionContext = ctx;
    return true;
}
bool XeFramebuffer::submitFamily(uint64_t fence, uint32_t ggtt, uint64_t guard, FamilyCompletion &pair) {
    return XE_ALLOW_LIVE_HW_START && pair.pipe && pair.event &&
        submitTransaction(fence, ggtt, guard, FamilyCompletion::signal, &pair);
}
bool XeFramebuffer::produced(uint64_t fence, uint64_t ns) {
    return pipe && pipe->produced(fence, ns);
}
xe::Panel::Result XeFramebuffer::displayIRQ(uint32_t master, uint64_t ns, bool expired) {
    if (!pipe) return xe::Panel::Result::Fault;
    auto result = source.handle(registers, *pipe, master, ns, expired);
    if (result == xe::Panel::Result::Restored) {
        complete = nullptr;
        completionContext = nullptr;
    }
    return result;
}

bool XeFBClientControl::start(IOService *p) {
    if (!XE_ALLOW_LIVE_HW_START) return false;
    auto fb = OSDynamicCast(XeFramebuffer, p);
    return fb && fb->transactions() && IOService::start(p);
}

extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeFramebuffer, "0.1.0", nullptr, nullptr)
}
