// SPDX-License-Identifier: MIT
#pragma once
#include "xe_avd.h"
#include <stdbool.h>

typedef struct xe_device xe_device;
typedef struct xe_job xe_job;
xe_device *xe_open(void);
void xe_close(xe_device *);
xe_job *xe_submit(xe_device *, unsigned index, uint32_t signature, IOSurfaceRef, void *output);
unsigned xe_poll(xe_job *, bool wait);
bool xe_finish(xe_job *);
xe_job *xe_prepare(xe_device *, unsigned index, uint32_t signature, IOSurfaceRef, void *output);
bool xe_enqueue(xe_job *);
