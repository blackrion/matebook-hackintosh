// SPDX-License-Identifier: MIT
#include "DisplayMachine.inc"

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
    static void done(OSObject *ctx, uint64_t fence, bool display, bool pipeVBL) {
        auto &p = *static_cast<XeDisplayPipe *>(ctx);
        bool notify;
        {
            xe::Locked guard(p.stateLock);
            notify=p.state.finish(fence,display);
        }
        XE_FIRST("XeGFX: pipe done display=%u fence=%llu vbl=%u notify=%u\n",
                 unsigned(display),fence,unsigned(pipeVBL),unsigned(notify));
        if (!notify) return;
        // +0xc0 wakes barrier waiters only. +0xd0 is the transaction
        // interrupt. Normal VBL delivery also drives it via +0x281.
        p.signal_event_interrupt();
        if (!pipeVBL) p.signalTransactionInterrupt(nullptr);
    }
    IOReturn perform(IOAccelDisplayPipeTransaction2 *,const xe::DisplayArgs &,xe::Flip &);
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
    bool ok;
    {
        xe::Locked guard(stateLock);
        ok=t && state.completed==t;
    }
    XE_FIRST("XeGFX: pipe isTransactionComplete result=%u\n",unsigned(ok));
    if (ok) XE_FIRST("XeGFX: pipe isTransactionComplete retired\n");
    return ok;
}
IOReturn XeDisplayPipe::submitTransaction(IOAccelDisplayPipeTransaction2 *t) {
    if (!t) return kIOReturnBadArgument;
    // 0x4d18c preserves prepare errors, otherwise returns 0xe0014042.
    // Family2 owns the four queue slots and resolves the barrier before
    // performing the head. Do not consume a fence on speculative enqueue.
    auto result=IOAccelDisplayPipe::submitTransaction(t);
    if (result==IOReturn(0xe0014042)) {
        xe::DisplayArgs a(t);
        XE_FIRST("XeGFX: pipe submit id=%u planes=%u dirty=0x%llx options=0x%x defer=0x%x\n",
                 a.id,a.planes,a.dirty,a.options,result);
    } else XE_FIRST("XeGFX: pipe submit prepare error=0x%x\n",result);
    return result;
}
IOReturn XeDisplayPipe::performTransaction(IOAccelDisplayPipeTransaction2 *t) {
    xe::DisplayArgs args(t);
    xe::Flip flip{};
    auto result=perform(t,args,flip);
    XE_FIRST("XeGFX: pipe performTransaction id=%u planes=%u dirty=0x%llx options=0x%x plane=0x%x surface=%u path=%s result=0x%x\n",
             args.id,args.planes,args.dirty,args.options,args.planeOptions,unsigned(args.surface!=nullptr),
             flip.display ? (flip.ggtt ? "linear":"vbl") : flip.dpt ? "tile4":"reject",result);
    if (result) XE_FIRST("XeGFX: pipe reject id=%u planes=%u dirty=0x%llx options=0x%x surface=%u path=%s result=0x%x\n",
                         args.id,args.planes,args.dirty,args.options,unsigned(args.surface!=nullptr),
             flip.display ? (flip.ggtt ? "linear":"vbl") : flip.dpt ? "tile4":"reject",result);
    else if (flip.display && flip.ggtt) XE_FIRST("XeGFX: pipe linear id=%u\n",args.id);
    else if (flip.dpt) XE_FIRST("XeGFX: pipe Tile4 id=%u\n",args.id);
    return result;
}
IOReturn XeDisplayPipe::perform(IOAccelDisplayPipeTransaction2 *t,const xe::DisplayArgs &args,xe::Flip &flip) {
    if (!t || !args.valid) return kIOReturnBadArgument;
    {
        xe::Locked guard(stateLock);
        if (!fb || state.transaction) return kIOReturnBusy;
    }
    Family::Transfer transfer{};
    if (!ops.decode(ops.ctx,args,flip,transfer)) return kIOReturnUnsupported;
    flip.event=args.event(t);
    {
        xe::Locked guard(stateLock);
        if (!fb || state.transaction) return kIOReturnBusy;
        state.resource=args.resource ? args.resource : this;
        if (!(transfer.acquire || flip.display ? state.begin(t,flip):state.submit(t,flip)))
            return kIOReturnBadArgument;
    }
    if (ops.submit(ops.ctx,fb,flip,transfer,this,done)) return kIOReturnSuccess;
    xe::Locked guard(stateLock);
    state.cancel();
    // NotReady leaves the head in place (0x4cc8a). Without an armed
    // producer there is no retry source. Report a terminal error instead.
    return kIOReturnNoResources;
}
void XeDisplayPipe::signalTransactionComplete(IOAccelEvent *event) {
    // Family2 invokes this after completion AND terminal errors. It is
    // not proof of a latch. No Intel vendor stamp was issued by begin.
    XE_FIRST("XeGFX: pipe signalTransactionComplete event=%u\n",unsigned(event!=nullptr));
}
