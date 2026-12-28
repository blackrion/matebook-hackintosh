// SPDX-License-Identifier: MIT
class XeDisplayMachine final : public IOAccelDisplayMachine {
    OSDeclareDefaultStructors(XeDisplayMachine)
public:
    Family ops{};
    bool start(IOService *p) override {
        XE_FIRST("XeGFX: machine service start\n");
        return XE_ALLOW_LIVE_HW_START && IOService::start(p);
    }
    bool start(IOPCIDevice *);
    void stop(IOService *p) override { if (XE_ALLOW_LIVE_HW_START) IOService::stop(p); }
    void displayModeWillChange();
    void displayModeDidChange();
};
// Family2 calls the private +0x858 slot, independently of IOService.
bool XeDisplayMachine::start(IOPCIDevice *p) {
    XE_FIRST("XeGFX: machine start\n");
    bool ok=XE_ALLOW_LIVE_HW_START && p && IOAccelDisplayMachine::start(p);
    XE_FIRST("XeGFX: machine returned ok=%u\n",unsigned(ok));
    return ok;
}
void XeDisplayMachine::displayModeWillChange() {
    XE_FIRST("XeGFX: machine mode will change\n");
    ops.mode(ops.ctx, false);
}
void XeDisplayMachine::displayModeDidChange() {
    XE_FIRST("XeGFX: machine mode changed\n");
    ops.mode(ops.ctx, true);
}
OSDefineMetaClassAndStructors(XeDisplayMachine, IOAccelDisplayMachine)

class XeDisplayPipe final : public IOAccelDisplayPipe {
    OSDeclareDefaultStructors(XeDisplayPipe)
    IOFramebuffer *fb = nullptr;
    // Family2 queries and the IRQ workloop are different serialization
    // domains. Keep this lock local to the small transaction state.
    IORecursiveLock *stateLock=nullptr;
    xe::Pipe state{};
    IOAccelResource2 *resources[3]{};
    void detachResource() {
        if (fb && state.resource) ops.cancel(ops.ctx, fb, this);
        for (auto &r:resources) if (r) {
            ops.destroy(ops.ctx,fb,r);
            r=nullptr;
        }
        xe::Locked guard(stateLock);
        state = {};
        fb=nullptr;
    }
    static void done(OSObject *ctx, uint64_t fence) {
        XE_FIRST("XeGFX: pipe done\n");
        auto &p = *static_cast<XeDisplayPipe *>(ctx);
        bool notify;
        {
            xe::Locked guard(p.stateLock);
            notify=fence ? p.state.latch(fence) && p.state.signal(p.state.pending.event)
                         : p.state.retireCancelled();
        }
        if (notify) p.signal_event_interrupt();
    }
public:
    Family ops{};
    using IOAccelDisplayPipe::init;
    bool init(IOGraphicsAccelerator2 *, IOAccelDisplayMachine *, IOFramebuffer *, unsigned);
    bool start(IOService *p) override {
        XE_FIRST("XeGFX: pipe start\n");
        return XE_ALLOW_LIVE_HW_START && fb && IOService::start(p);
    }
    void stop(IOService *p) override {
        detachResource();
        if (XE_ALLOW_LIVE_HW_START) IOService::stop(p);
    }
    void free() override {
        detachResource();
        if (stateLock) IORecursiveLockFree(stateLock);
        stateLock=nullptr;
        IOAccelDisplayPipe::free();
    }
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
    XE_FIRST("XeGFX: pipe init index=%u\n",index);
    if (!XE_ALLOW_LIVE_HW_START || index || fb || !gpu || !machine || !framebuffer ||
        !ops.framebuffer || !ops.destroy || !ops.submit || !ops.cancel || !ops.decode)
        return false;
    if (!stateLock) stateLock=IORecursiveLockAlloc();
    if (!stateLock) return false;
    fb = framebuffer;
    bool ok=IOAccelDisplayPipe::init(gpu, machine, fb, index);
    XE_FIRST("XeGFX: pipe init returned ok=%u\n",unsigned(ok));
    if (ok) return true;
    detachResource();
    return false;
}
IOAccelSysMemory *XeDisplayPipe::initFramebufferResource(unsigned index, IOAccelResource2 *r) {
    XE_FIRST("XeGFX: pipe resource index=%u\n",index);
    if (!fb || !r || index>=3 || resources[index]) return nullptr;
    for (auto entry:resources) if (entry==r) return nullptr;
    auto memory=ops.framebuffer(ops.ctx,fb,r);
    if (memory) resources[index]=r;
    return memory;
}
void XeDisplayPipe::destroyFramebufferResource(unsigned index, IOAccelResource2 *r) {
    XE_FIRST("XeGFX: pipe destroy resource\n");
    if (index>=3 || !r || resources[index]!=r) return;
    if (state.resource==r) {
        ops.cancel(ops.ctx,fb,this);
        xe::Locked guard(stateLock);
        state={};
    }
    ops.destroy(ops.ctx,fb,r);
    resources[index]=nullptr;
}
bool XeDisplayPipe::isTransactionComplete(IOAccelDisplayPipeTransaction2 *t) {
    XE_FIRST("XeGFX: pipe isTransactionComplete\n");
    xe::Locked guard(stateLock);
    return t && state.completed == t;
}
IOReturn XeDisplayPipe::performTransaction(IOAccelDisplayPipeTransaction2 *t) {
    XE_FIRST("XeGFX: pipe performTransaction\n");
    // Family2 retries deferred work at 4ca2a. Never submit a second flip.
    {
        xe::Locked guard(stateLock);
        if (t && (state.transaction == t || state.completed == t)) return kIOReturnSuccess;
    }
    return submitTransaction(t);
}
IOReturn XeDisplayPipe::submitTransaction(IOAccelDisplayPipeTransaction2 *t) {
    XE_FIRST("XeGFX: pipe submit\n");
    xe::Flip flip{};
    {
        xe::Locked guard(stateLock);
        if (!fb || !t || state.transaction) return kIOReturnBadArgument;
    }
    void *resource=nullptr;
    Family::Transfer transfer{};
    for (auto r:resources) if (r && ops.decode(ops.ctx,t,r,flip,transfer)) {
        resource=r;
        break;
    }
    if (!resource && ops.decode(ops.ctx,t,nullptr,flip,transfer)) resource=this;
    if (!resource) return kIOReturnNotReady;
    flip.dpt=true;
    // Both Family2 completion paths pass the embedded event, never a
    // pointer decoded from a client submission (4cba2, 4d43d).
    flip.event = reinterpret_cast<uint8_t *>(t) + 0xa0;
    {
        xe::Locked guard(stateLock);
        if (!fb || state.transaction) return kIOReturnNotReady;
        state.resource=resource;
        if (!(transfer.acquire ? state.begin(t,flip):state.submit(t,flip))) return kIOReturnBadArgument;
    }
    if (ops.submit(ops.ctx, fb, flip, transfer, this, done)) return kIOReturnSuccess;
    xe::Locked guard(stateLock);
    state.cancel();
    return kIOReturnNotReady;
}
void XeDisplayPipe::signalTransactionComplete(IOAccelEvent *event) {
    XE_FIRST("XeGFX: pipe signalTransactionComplete\n");
    {
        xe::Locked guard(stateLock);
        if (!state.signal(event)) return;
    }
    signal_event_interrupt();
}
