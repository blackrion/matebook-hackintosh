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
    IOAccelResource2 *resources[3]{};
    void detachResource() {
        if (state.transaction) ops.cancel(ops.ctx, fb, this);
        for (auto &r:resources) if (r) {
            ops.destroy(ops.ctx,fb,r);
            r=nullptr;
        }
        state = {};
    }
    static void done(void *ctx, uint64_t fence) {
        auto &p = *static_cast<XeDisplayPipe *>(ctx);
        if (!fence) {
            if (p.state.retireCancelled()) p.signal_event_interrupt();
            return;
        }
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
    IOAccelSysMemory *initFramebufferResource(unsigned, IOAccelResource2 *);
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
        !ops.framebuffer || !ops.destroy || !ops.submit || !ops.cancel || !ops.decode)
        return false;
    fb = framebuffer;
    if (IOAccelDisplayPipe::init(gpu, machine, fb, index)) return true;
    detachResource();
    fb = nullptr;
    return false;
}
IOAccelSysMemory *XeDisplayPipe::initFramebufferResource(unsigned index, IOAccelResource2 *r) {
    if (!fb || !r || index>=3 || resources[index]) return nullptr;
    for (auto entry:resources) if (entry==r) return nullptr;
    auto memory=ops.framebuffer(ops.ctx,fb,r);
    if (memory) resources[index]=r;
    return memory;
}
void XeDisplayPipe::destroyFramebufferResource(unsigned index, IOAccelResource2 *r) {
    if (index>=3 || !r || resources[index]!=r) return;
    if (state.resource==r) {
        if (state.transaction) ops.cancel(ops.ctx,fb,this);
        state={};
    }
    ops.destroy(ops.ctx,fb,r);
    resources[index]=nullptr;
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
    if (!t || state.transaction) return kIOReturnBadArgument;
    state.resource=nullptr;
    Family::Transfer transfer{};
    for (auto r:resources) if (r && ops.decode(ops.ctx,t,r,flip,transfer)) {
        state.resource=r;
        break;
    }
    if (!state.resource && ops.decode(ops.ctx,t,nullptr,flip,transfer)) state.resource=this;
    if (!state.resource) return kIOReturnNotReady;
    flip.dpt=true;
    // Both Family2 completion paths pass the embedded event, never a
    // pointer decoded from a client submission (4cba2, 4d43d).
    flip.event = reinterpret_cast<uint8_t *>(t) + 0xa0;
    if (!(transfer.acquire ? state.begin(t,flip):state.submit(t,flip))) return kIOReturnBadArgument;
    if (ops.submit(ops.ctx, fb, flip, transfer, this, done)) return kIOReturnSuccess;
    state.cancel();
    return kIOReturnNotReady;
}
void XeDisplayPipe::signalTransactionComplete(IOAccelEvent *event) {
    if (state.signal(event)) signal_event_interrupt();
}
