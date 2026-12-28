// SPDX-License-Identifier: MIT
#pragma once
#ifdef KERNEL
#include <IOKit/IOLib.h>
#define FLMH_LOG(...) IOLog(__VA_ARGS__)
#else
#define FLMH_LOG(...) ((void)0)
#endif
