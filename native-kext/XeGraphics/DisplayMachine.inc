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
    bool displayModeWillChange();
    bool displayModeDidChange();
};
// Family2 calls the private +0x858 slot, independently of IOService.
bool XeDisplayMachine::start(IOPCIDevice *p) {
    XE_FIRST("XeGFX: machine start\n");
    bool ok=XE_ALLOW_LIVE_HW_START && p && IOAccelDisplayMachine::start(p);
    XE_FIRST("XeGFX: machine returned ok=%u\n",unsigned(ok));
    return ok;
}
// Family2 consumes AL at 0xe20a and 0xe306. A void tail call here
// accidentally returns the low byte of ops.ctx and can enter 0x5760f.
bool XeDisplayMachine::displayModeWillChange() {
    XE_FIRST("XeGFX: machine mode will change\n");
    ops.mode(ops.ctx, false);
    return true;
}
bool XeDisplayMachine::displayModeDidChange() {
    XE_FIRST("XeGFX: machine mode changed\n");
    ops.mode(ops.ctx, true);
    return true;
}
static_assert(__is_same(decltype(&XeDisplayMachine::displayModeWillChange),bool (XeDisplayMachine::*)()) &&
              __is_same(decltype(&XeDisplayMachine::displayModeDidChange),bool (XeDisplayMachine::*)()));
OSDefineMetaClassAndStructors(XeDisplayMachine, IOAccelDisplayMachine)
