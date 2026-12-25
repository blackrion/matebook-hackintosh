// SPDX-License-Identifier: MIT
// Shared sysctl ABI (debug.hybridpm.state) between HybridPM.kext and hpmstat.
#ifndef HYBRIDPM_HPM_ABI_H
#define HYBRIDPM_HPM_ABI_H

#include <stdint.h>

#define HPM_ABI_VERSION 1u
#define HPM_MAX_CPUS    64

struct HpmCpu {
	uint64_t aperf, mperf, hwpReq, hwpCap;
	uint8_t type, temp, pad[6];
};

struct HpmState {
	uint32_t version, ncpu, tjmax, pkgTemp;
	uint64_t tsc, pkgEnergy, iaEnergy, gtEnergy, raplUnit, pkgPowerLimit, mchPowerLimit, perfLimitReasons, powerCtl,
	         turboRatio, turboRatioCores, platformInfo;
	struct HpmCpu cpu[HPM_MAX_CPUS];
};

#ifdef __cplusplus
static_assert(sizeof(HpmCpu) == 40, "HpmCpu ABI size");
#else
_Static_assert(sizeof(struct HpmCpu) == 40, "HpmCpu ABI size");
#endif

#endif
