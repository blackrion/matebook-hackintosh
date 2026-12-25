// SPDX-License-Identifier: MIT
/* Boot-arg helper for IntelXe.kext, IntelXeFB.kext, NMXAccel and NMXAGDC.
 * Kernel-only (included by the kexts, not by user space). */
#ifndef INTELXE_BOOTARGS_H
#define INTELXE_BOOTARGS_H
#include <pexpert/pexpert.h>

static inline bool intelxeBootArg(const char *who, const char *name, void *val, int size)
{
	(void)who;
	return PE_parse_boot_argn(name, val, size);
}
#endif
