// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include "Gate.hpp"
#include "hw/VBlank.hpp"
#include "core/Callbacks.hpp"
#include <IOKit/IOLocks.h>
#include "../XeGraphics/hw/DisplayLink.hpp"
#include <kern/clock.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <mach/kmod.h>

class XeFBClientControl final : public AppleGraphicsDeviceControl {
    OSDeclareDefaultStructors(XeFBClientControl)
    xe::Control state;
public:
    bool start(IOService *p) override;
    void stop(IOService *p) override { state.setOnline(false); if (XE_ALLOW_LIVE_HW_START) AppleGraphicsDeviceControl::stop(p); }
    IOReturn vendor_doDeviceAttribute(unsigned int, unsigned long *, unsigned long,
                                      unsigned long *, unsigned long *, IOExternalMethodArguments *);
};
IOReturn XeFBClientControl::vendor_doDeviceAttribute(unsigned int selector, unsigned long *input, unsigned long bytes,
                                                     unsigned long *out, unsigned long *size, IOExternalMethodArguments *) {
    switch (state.query(selector, bytes, out, size, input)) {
        case xe::Control::Success: return kIOReturnSuccess;
        case xe::Control::Invalid: return kIOReturnBadArgument;
        case xe::Control::Offline: return kIOReturnNotReady;
        default: return kIOReturnUnsupported;
    }
}
static_assert(sizeof(XeFBClientControl) == 0x118);
OSDefineMetaClassAndStructors(XeFBClientControl, AppleGraphicsDeviceControl)

class XeFramebuffer final : public IOFramebuffer {
    OSDeclareDefaultStructors(XeFramebuffer)
    xe::Bar0 bar;
    xe::VBlankCallback<OSObject> vbl;
    IORecursiveLock *lock = nullptr;
    struct Guard {
        IORecursiveLock *gate;
        explicit Guard(IORecursiveLock *l) : gate(l) { IORecursiveLockLock(l); }
        ~Guard() { IORecursiveLockUnlock(gate); }
    };
    xe::VBlank source;
    xe::XeMMIO registers{};
    xe::Transaction *pipe = nullptr;
    XeFBClientControl *control = nullptr;
    using Completion = void (*)(void *, uint64_t);
    Completion complete = nullptr;
    void *completionContext = nullptr;
    using Mode = xe::PanelMode;
    void unwind() {
        Guard guard(lock);
        vbl.clear();
        if (pipe) pipe->activity();
        if (complete) signalTransactionComplete(0);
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
        if (!lock) lock = IORecursiveLockAlloc();
        if (!lock) return false;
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
    void free() override {
        if (lock) IORecursiveLockFree(lock);
        IOFramebuffer::free();
    }
    IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc fn, OSObject *target,
                                      void *ref, void **id) override {
        if (type != kIOFBVBLInterruptType) return kIOReturnUnsupported;
        if (!fn || !id) return kIOReturnBadArgument;
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        if (!pipe) return kIOReturnNotReady;
        auto token = vbl.install(fn, target, ref);
        if (!token) return kIOReturnBusy;
        *id = reinterpret_cast<void *>(token);
        return kIOReturnSuccess;
    }
    IOReturn unregisterInterrupt(void *id) override {
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        return vbl.remove(uintptr_t(id)) ? kIOReturnSuccess : kIOReturnBadArgument;
    }
    IOReturn setInterruptState(void *id, UInt32 state) override {
        if (!lock) return kIOReturnNotReady;
        Guard guard(lock);
        return vbl.enable(uintptr_t(id), state != 0) ? kIOReturnSuccess : kIOReturnBadArgument;
    }
    IOReturn setDisplayMode(IODisplayModeID id, IOIndex depth) override {
        if (id != 1 || depth) return kIOReturnUnsupported;
        return pipe ? kIOReturnSuccess : kIOReturnNotReady;
    }
    xe::Transaction *transactions() const { return pipe; }
    // Serialized by the display owner with producer and IRQ callbacks.
    bool submitTransaction(uint64_t fence, uint32_t ggtt, uint64_t guard, Completion, void *, bool);
    bool connectDisplay(Family &);
    using IOFramebuffer::callPlatformFunction;
    IOReturn callPlatformFunction(const char *name, bool wait, void *a, void *b, void *c, void *d) override {
        if (!name || strcmp(name, "XeConnectDisplayV1"))
            return IOService::callPlatformFunction(name, wait, a, b, c, d);
        if (!XE_ALLOW_LIVE_HW_START || !a || !b || !c || !lock) return kIOReturnBadArgument;
        auto gpu = static_cast<IOService *>(a);
        Guard guard(lock);
        if (!gpu->metaCast("XeGraphics") || gpu->getProvider() != getProvider() ||
            isInactive() || !connectDisplay(*static_cast<Family *>(b))) return kIOReturnNotReady;
        *static_cast<DisplayLink *>(c) = {this,
            [](IOFramebuffer *fb, uint32_t master) {
                static_cast<XeFramebuffer *>(fb)->displayIRQ(master, nowNS(), false);
            },
            [](IOFramebuffer *fb, uint64_t token) {
                static_cast<XeFramebuffer *>(fb)->produced(token, nowNS());
            }};
        return kIOReturnSuccess;
    }
    static uint64_t nowNS() {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns;
    }
    bool requestIdle(const xe::IdleWindow &);
    IOReturn setCursorImage(void *image) override {
        if (!pipe || !pipe->activity()) return kIOReturnNotReady;
        return IOFramebuffer::setCursorImage(image);
    }
    IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override {
        if (!pipe || !pipe->activity()) return kIOReturnNotReady;
        return IOFramebuffer::setCursorState(x,y,visible);
    }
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
        out->flags = kDisplayModeValidFlag | kDisplayModeDefaultFlag;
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
static_assert(sizeof(XeFramebuffer) == sizeof(IOFramebuffer) + 136);
OSDefineMetaClassAndStructors(XeFramebuffer, IOFramebuffer)

bool XeFramebuffer::submitTransaction(uint64_t fence, uint32_t ggtt, uint64_t guard,
                                      Completion callback, void *ctx, bool dpt) {
    Guard held(lock);
    if (!pipe || !callback || complete || !pipe->submitTransaction(fence, ggtt, guard, dpt)) return false;
    complete = callback;
    completionContext = ctx;
    return true;
}
// The display owner binds these callbacks before prepareBoot, and drains
// producer/IRQ callbacks before destruction. No cross-kext vtable casts.
bool XeFramebuffer::connectDisplay(Family &ops) {
    if (!XE_ALLOW_LIVE_HW_START || !pipe) return false;
    ops.submit = [](void *, IOFramebuffer *fb, xe::Flip f, void *p, Completion done) {
        auto target = OSDynamicCast(XeFramebuffer, fb);
        return target && target->submitTransaction(f.fence, f.ggtt, f.guard, done, p, f.dpt);
    };
    ops.cancel = [](void *, IOFramebuffer *fb, void *p) {
        auto target = OSDynamicCast(XeFramebuffer, fb);
        if (!target || !target->lock) return;
        Guard guard(target->lock);
        if (target->completionContext != p) return;
        target->complete = nullptr;
        target->completionContext = nullptr;
    };
    return true;
}
bool XeFramebuffer::requestIdle(const xe::IdleWindow &window) {
    return XE_ALLOW_LIVE_HW_START && pipe && pipe->requestIdle(window);
}
bool XeFramebuffer::produced(uint64_t fence, uint64_t ns) {
    Guard guard(lock);
    return pipe && pipe->produced(fence, ns);
}
xe::Panel::Result XeFramebuffer::displayIRQ(uint32_t master, uint64_t ns, bool expired) {
    if (!lock) return xe::Panel::Result::Fault;
    Guard guard(lock);
    if (!pipe) return xe::Panel::Result::Fault;
    auto previous = source.count();
    auto result = source.handle(registers, *pipe, master, ns, expired);
    if (previous != source.count()) vbl.deliver();
    if (result == xe::Panel::Result::Restored) signalTransactionComplete(0);
    return result;
}

bool XeFBClientControl::start(IOService *p) {
    if (!XE_ALLOW_LIVE_HW_START) return false;
    auto fb = OSDynamicCast(XeFramebuffer, p);
    if (!fb || !fb->transactions() || !AppleGraphicsDeviceControl::start(p)) return false;
    state.setOnline(true);
    return true;
}

extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeFramebuffer, "0.1.0", nullptr, nullptr)
}
