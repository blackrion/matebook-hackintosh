// SPDX-License-Identifier: MIT
class XeDisplayMachine final : public IOAccelDisplayMachine {
    OSDeclareDefaultStructors(XeDisplayMachine)
public:
    Family ops{};
    bool start(IOService *p) override { return XE_ALLOW_LIVE_HW_START && IOService::start(p); }
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOService::stop(p); }
    void displayModeWillChange();
    void displayModeDidChange();
};
void XeDisplayMachine::displayModeWillChange() { ops.mode(ops.ctx, false); }
void XeDisplayMachine::displayModeDidChange() { ops.mode(ops.ctx, true); }
OSDefineMetaClassAndStructors(XeDisplayMachine, IOAccelDisplayMachine)

class XeDisplayPipe final : public IOAccelDisplayPipe {
    OSDeclareDefaultStructors(XeDisplayPipe)
    IOFramebuffer *fb = nullptr;
    xe::Pipe state{};
    void detachResource() {
        if (state.transaction) ops.cancel(ops.ctx, fb, this);
        if (state.resource) ops.destroy(ops.ctx, fb, static_cast<IOAccelResource2 *>(state.resource));
        state = {};
    }
    static void done(void *ctx, uint64_t fence) {
        auto &p = *static_cast<XeDisplayPipe *>(ctx);
        if (!fence) { p.state.cancel(); return; }
        if (p.state.latch(fence))
            p.signalTransactionComplete(static_cast<IOAccelEvent *>(p.state.pending.event));
    }
public:
    Family ops{};
    using IOAccelDisplayPipe::init;
    bool init(IOGraphicsAccelerator2 *, IOAccelDisplayMachine *, IOFramebuffer *, unsigned);
    bool start(IOService *p) override { return XE_ALLOW_LIVE_HW_START && fb && IOService::start(p); }
    void stop(IOService *p) override {
        detachResource();
        if (XE_ALLOW_LIVE_HW_START) IOService::stop(p);
    }
    void free() override { detachResource(); IOAccelDisplayPipe::free(); }
    IOAccelVidMemory *initFramebufferResource(unsigned, IOAccelResource2 *);
    void destroyFramebufferResource(unsigned, IOAccelResource2 *);
    bool isTransactionComplete(IOAccelDisplayPipeTransaction2 *);
    IOReturn performTransaction(IOAccelDisplayPipeTransaction2 *);
    IOReturn submitTransaction(IOAccelDisplayPipeTransaction2 *);
    void signalTransactionComplete(IOAccelEvent *);
};
OSDefineMetaClassAndStructors(XeDisplayPipe, IOAccelDisplayPipe)
bool XeDisplayPipe::init(IOGraphicsAccelerator2 *gpu, IOAccelDisplayMachine *machine,
                         IOFramebuffer *framebuffer, unsigned index) {
    if (!XE_ALLOW_LIVE_HW_START || index || fb || !gpu || !machine || !framebuffer ||
        !ops.framebuffer || !ops.destroy || !ops.submit || !ops.cancel || !ops.decode || !ops.signal)
        return false;
    fb = framebuffer;
    if (IOAccelDisplayPipe::init(gpu, machine, fb, index)) return true;
    detachResource();
    fb = nullptr;
    return false;
}
IOAccelVidMemory *XeDisplayPipe::initFramebufferResource(unsigned index, IOAccelResource2 *r) {
    if (!fb || index || !state.bind(r)) return nullptr;
    auto memory = ops.framebuffer(ops.ctx, fb, r);
    if (!memory) state = {};
    return memory;
}
void XeDisplayPipe::destroyFramebufferResource(unsigned index, IOAccelResource2 *r) {
    if (!index && r && state.resource == r) detachResource();
}
bool XeDisplayPipe::isTransactionComplete(IOAccelDisplayPipeTransaction2 *t) {
    return t && state.completed == t;
}
IOReturn XeDisplayPipe::performTransaction(IOAccelDisplayPipeTransaction2 *t) {
    // Family2 retries deferred work at 4ca2a. Never submit a second flip.
    if (t && (state.transaction == t || state.completed == t)) return kIOReturnSuccess;
    return submitTransaction(t);
}
IOReturn XeDisplayPipe::submitTransaction(IOAccelDisplayPipeTransaction2 *t) {
    xe::Flip flip{};
    if (!t || !state.resource || state.transaction ||
        !ops.decode(ops.ctx, t, state.resource, flip)) return kIOReturnBadArgument;
    if (!ops.scanout || !(flip.ggtt=ops.scanout(ops.hardware))) return kIOReturnNotReady;
    flip.dpt=true;
    // Both Family2 completion paths pass the embedded event, never a
    // pointer decoded from a client submission (4cba2, 4d43d).
    flip.event = reinterpret_cast<uint8_t *>(t) + 0xa0;
    if (!state.submit(t, flip)) return kIOReturnBadArgument;
    if (ops.submit(ops.ctx, fb, flip, this, done)) return kIOReturnSuccess;
    state.cancel();
    return kIOReturnNotReady;
}
void XeDisplayPipe::signalTransactionComplete(IOAccelEvent *event) {
    if (state.signal(event)) ops.signal(ops.ctx, event);
}
