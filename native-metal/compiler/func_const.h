// SPDX-License-Identifier: MIT
#pragma once
#include "../air/air_bc.h"
#include "compiler/nir/nir_builder.h"

// Preserve floating point payloads (including signed zero) as raw AIR bits.
static inline nir_def *nm_fc_immediate(nir_builder *b, const nm_func_const_t *fc) {
    unsigned width=nm_fc_width(fc->type), bits=nm_fc_bits(fc->type);
    nir_const_value lanes[4];
    for (unsigned j=0; j<width; j++)
        lanes[j]=nir_const_value_for_raw_uint(fc->bits[j],bits);
    return nir_build_imm(b,width,bits,lanes);
}
