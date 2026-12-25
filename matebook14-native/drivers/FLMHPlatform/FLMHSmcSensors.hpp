#ifndef FLMH_SMC_SENSORS_HPP
#define FLMH_SMC_SENSORS_HPP

#include <IOKit/IOService.h>

class FLMHSmcSensors : public IOService {
    OSDeclareDefaultStructors(FLMHSmcSensors)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;
};

void flmhPlatformPowerState(bool awake);

#endif
