// SPDX-License-Identifier: MIT
#include "Private.hpp"
#include <IOKit/graphics/IOFramebuffer.h>
#include <mach/kmod.h>

class XeFramebuffer final : public IOFramebuffer {
    OSDeclareDefaultStructors(XeFramebuffer)
public:
    bool start(IOService *) override { return false; }
    void stop(IOService *) override {}
    IODeviceMemory *getApertureRange(IOPixelAperture) override { return nullptr; }
    const char *getPixelFormats() override { return ""; }
    IOItemCount getDisplayModeCount() override { return 0; }
    IOReturn getDisplayModes(IODisplayModeID *) override { return kIOReturnUnsupported; }
    IOReturn getInformationForDisplayMode(IODisplayModeID, IODisplayModeInformation *) override {
        return kIOReturnUnsupported;
    }
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
    IOReturn getPixelInformation(IODisplayModeID, IOIndex, IOPixelAperture,
                                 IOPixelInformation *) override { return kIOReturnUnsupported; }
    IOReturn getCurrentDisplayMode(IODisplayModeID *, IOIndex *) override {
        return kIOReturnUnsupported;
    }
};
static_assert(sizeof(IOFramebuffer) == 0x1d0); // IOGraphicsFamily 0xbe55
static_assert(sizeof(XeFramebuffer) == sizeof(IOFramebuffer));
OSDefineMetaClassAndStructors(XeFramebuffer, IOFramebuffer)

class XeFBClientControl final : public AppleGraphicsDeviceControl {
    OSDeclareDefaultStructors(XeFBClientControl)
public:
    bool start(IOService *) override { return false; }
    void stop(IOService *) override {}
    IOReturn vendor_doDeviceAttribute(unsigned int, unsigned long *, unsigned long,
                                      unsigned long *, unsigned long *, IOExternalMethodArguments *);
};
IOReturn XeFBClientControl::vendor_doDeviceAttribute(unsigned int, unsigned long *, unsigned long,
                                                     unsigned long *, unsigned long *, IOExternalMethodArguments *) {
    return kIOReturnUnsupported;
}
static_assert(sizeof(XeFBClientControl) == sizeof(AppleGraphicsDeviceControl));
OSDefineMetaClassAndStructors(XeFBClientControl, AppleGraphicsDeviceControl)
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.XeFramebuffer, "0.1.0", nullptr, nullptr)
}
