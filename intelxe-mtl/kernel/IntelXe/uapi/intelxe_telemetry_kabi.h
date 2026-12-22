// SPDX-License-Identifier: MIT
#pragma once
#include "intelxe_sensors.h"

// intelxeGpuTelemetry: p1 is a caller-owned sample with version set on entry.
#define INTELXE_TELEMETRY_KABI_VERSION 1u
#define INTELXE_TELEM_FREQ (1u << 0)
#define INTELXE_TELEM_TEMP (1u << 1)
#define INTELXE_TELEM_ENGINES (1u << 2)

struct IntelXeTelemetryEngine {
	uint16_t engine_class, engine_instance, gt_id, flags;
	uint64_t active_ticks, total_ticks;
};

struct IntelXeGpuTelemetry {
	uint32_t version, valid, core_count, act_mhz;
	int32_t pkg_temp_c;
	uint32_t state, engine_count, reserved;
	struct IntelXeTelemetryEngine engines[INTELXE_SENSORS_MAX_ENGINES];
};
