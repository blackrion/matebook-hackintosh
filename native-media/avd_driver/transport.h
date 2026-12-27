// SPDX-License-Identifier: MIT
#pragma once
#include "xe_avd.h"
#include <stdbool.h>

typedef struct xe_device xe_device;
typedef struct xe_job xe_job;
xe_device *xe_open(void);
void xe_close(xe_device *);
xe_job *xe_submit(xe_device *, unsigned index, IOSurfaceRef);
unsigned xe_poll(xe_job *, bool wait);
void xe_finish(xe_job *);
