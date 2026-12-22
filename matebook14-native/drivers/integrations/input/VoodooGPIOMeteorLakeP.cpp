// SPDX-License-Identifier: GPL-2.0
//
//  VoodooGPIOMeteorLakeP.cpp
//  VoodooGPIO
//
//  Meteor Lake-P / Arrow Lake-H (INTC1083 / INTC105E) personality.
//  Ported from Linux drivers/pinctrl/intel/pinctrl-meteorlake.c and
//  Fromnowon/ThinkBook-14-G7-IAH-Hackintosh@4da046f033de96862c6ea64e717923fe02ea2a67.
//

#include "VoodooGPIOMeteorLakeP.hpp"

OSDefineMetaClassAndStructors(VoodooGPIOMeteorLakeP, VoodooGPIOIntel);

bool VoodooGPIOMeteorLakeP::start(IOService *provider) {
    this->pins = mtlp_pins;
    this->npins = ARRAY_SIZE(mtlp_pins);
    this->communities = mtlp_communities;
    this->ncommunities = ARRAY_SIZE(mtlp_communities);

    IOLog("%s::Loading GPIO Data for MeteorLake-P\n", getName());

    return VoodooGPIOIntel::start(provider);
}
