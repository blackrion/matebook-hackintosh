// SPDX-License-Identifier: MIT
#pragma once
#ifndef XE_ALLOW_LIVE_HW_START
#define XE_ALLOW_LIVE_HW_START 0
#endif
static_assert(XE_ALLOW_LIVE_HW_START == 0 || XE_ALLOW_LIVE_HW_START == 1);
