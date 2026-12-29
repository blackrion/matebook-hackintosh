// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Mesa Gen12.5 packet packing uses plain PPGTT addresses. No device or transport.
#define __gen_user_data void
#define __gen_address_type uint64_t
#define __gen_combine_address(data, location, address, delta) ((uint64_t)(address) + (uint32_t)(delta))
#include "intel/genxml/gen125_pack.h"
