// SPDX-License-Identifier: MIT
#pragma once

#include "../air/air_bc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *binary;            // Heap-allocated Intel Xe-LPG (12.70) EU machine code
    bool validated;
    uint32_t binary_size;       // Total bytes in `binary`
    uint32_t prog_offset;       // Entry offset for chosen SIMD variant
    uint32_t simd_size;         // 8, 16, or 32
    uint32_t local_size[3];     // Compiled workgroup size
    uint32_t push_size;         // Push constant bytes (buffer 64-bit GPU VAs)
    uint32_t curbe_read_length; // In 32-byte GRF units
    uint32_t scratch_bytes;   // Per-thread scratch required by BRW
    uint32_t shared_bytes, preferred_slm;
    bool uses_barrier;
    uint32_t grf_count;         // GRFs per thread (for InterfaceDescriptorData)
    uint32_t threads_per_tg;    // Number of EU threads per threadgroup
    uint32_t right_mask;        // Right execution mask for COMPUTE_WALKER
    uint8_t generate_local_id;  // Bitmask for COMPUTE_WALKER EmitLocal / GenerateLocalID
    uint8_t walk_order;         // COMPUTE_WALKER WalkOrder (INTEL_WALK_ORDER_*)
    uint32_t max_cs_threads;    // Hardware max_cs_threads * subslice_total for CFE_STATE
    bool uses_inline_data;      // True if push data fits in COMPUTE_WALKER inline data
    uint32_t num_buffers;       // Highest buffer index + 1
    double compile_ms;          // Wall-clock AIR->NIR->ISA compile time
} nm_intel_cs_binary_t;

// Compile a decoded AIR compute module directly to Intel Xe-LPG (8086:7D55, gfx 12.70)
// EU machine code via NIR + Mesa brw_compiler. Zero Vulkan, zero SPIR-V, zero libLLVM.
bool nm_compile_air_to_intel_cs(const nm_air_module_t *mod,
                                uint32_t local_size_x,
                                nm_intel_cs_binary_t *out,
                                char *err, size_t err_cap);

void nm_intel_cs_binary_dispose(nm_intel_cs_binary_t *bin);

#ifdef __cplusplus
}
#endif
