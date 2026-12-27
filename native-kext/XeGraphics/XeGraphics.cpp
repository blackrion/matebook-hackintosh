// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include <mach/kmod.h>

class XeGraphics final : public IOGraphicsAccelerator2 {
    OSDeclareAbstractStructors(XeGraphics)
public:
    IOWorkLoop *getWorkLoop() const override { return nullptr; }
    bool start(IOService *) override { return false; }
    void stop(IOService *) override {}
    using IOService::newUserClient;
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **client) override {
        if (client) *client = nullptr;
        return kIOReturnUnsupported;
    }
};
static_assert(sizeof(XeGraphics) == sizeof(IOGraphicsAccelerator2));
OSDefineMetaClassAndAbstractStructors(XeGraphics, IOGraphicsAccelerator2)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeGraphics, "0.1.0", nullptr, nullptr)
}
