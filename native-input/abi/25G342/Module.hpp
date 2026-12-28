// SPDX-License-Identifier: MIT
#pragma once
#include <mach/kmod.h>

// mach/kmod.h packs kmod_info at four-byte alignment even on x86_64.
static_assert(__builtin_offsetof(kmod_info_t,start)==180);
static_assert(__builtin_offsetof(kmod_info_t,stop)==188);
extern "C" {
static kmod_start_func_t moduleStart;
static kmod_stop_func_t moduleStop;
static kern_return_t moduleStart(kmod_info_t *,void *) { return KERN_SUCCESS; }
static kern_return_t moduleStop(kmod_info_t *,void *) { return KERN_SUCCESS; }
}
