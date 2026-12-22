// SPDX-License-Identifier: MIT
/*
 * Contains material from Linux drivers/gpu/drm/xe: xe_lrc.c and regs/xe_lrc_layout.h.
 *
 * Copyright © 2021 Intel Corporation
 * Copyright (c) 2026 Yusuf İhsan Kılınç (this adaptation)
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
// Logical ring context (LRC) image for the Xe2 copy engine, from Linux v7.2 drivers/gpu/drm/xe/xe_lrc.c (MIT,
// Copyright Intel Corporation): set_offsets(), XE2_CTX_COMMON, xe2_bcs_offsets, set_context_control(), and the
// layout of regs/xe_lrc_layout.h. Graphics 20.01 has no indirect ring state (graphics_xe2), so the ring registers
// live in the context image.
#pragma once
#include <stdint.h>

#include "xe_probe_lrc.inc"

// DRM render/copy/video/enhance/compute -> GuC. Production Xe2 compute retains its XCS list.
static inline const uint8_t *xeLrcOffsets(uint32_t gfx, unsigned drm) {
	static constexpr uint8_t classes[] = {0, 3, 1, 2, 4};
	if (gfx >= 2000 && drm == 4) return xp_xe2_xcs_offsets;
	return drm < 5 ? regOffsets(gfx, classes[drm]) : nullptr;
}

// MI commands (instructions/xe_mi_commands.h, xe_instr_defs.h)
#define MI_INSTR(op) ((uint32_t)(op) << 23)
#define MI_NOOP MI_INSTR(0x0)
#define MI_ARB_ON_OFF MI_INSTR(0x8)
#define   MI_ARB_ENABLE 1u
#define MI_BATCH_BUFFER_END MI_INSTR(0xa)
#define MI_STORE_DATA_IMM MI_INSTR(0x20)
#define   MI_SDI_GGTT (1u << 22)
#define   MI_SDI_NUM_DW(x) ((x) + 3 - 2)
#define   MI_SDI_NUM_QW(x) ((2 * (x) + 3 - 2) | 1u << 21)   // bit 21: the store is a qword
#define MI_LOAD_REGISTER_IMM MI_INSTR(0x22)
#define   MI_LRI_LRM_CS_MMIO (1u << 19)
#define   MI_LRI_FORCE_POSTED (1u << 12)
#define   MI_LRI_NUM_REGS(x) (2 * (x) + 1 - 2)

// Context image dword indices (regs/xe_lrc_layout.h)
#define CTX_CONTEXT_CONTROL (0x02 + 1)
#define CTX_RING_HEAD (0x04 + 1)
#define CTX_RING_TAIL (0x06 + 1)
#define CTX_RING_START (0x08 + 1)
#define CTX_RING_CTL (0x0a + 1)
#define CTX_TIMESTAMP (0x22 + 1)
#define CTX_ASID (0x2e + 1)
#define CTX_PDP0_UDW (0x30 + 1)
#define CTX_PDP0_LDW (0x32 + 1)

static inline void lrcSetOffsets(uint32_t *regs, const uint8_t *data, uint32_t base) {
	while (*data) {
		if (*data & 0x80) {
			regs += *data++ & 0x7f;
			continue;
		}
		uint8_t count = *data & 0x3f, flags = *data >> 6;
		data++;
		*regs = MI_LOAD_REGISTER_IMM | MI_LRI_NUM_REGS(count) | MI_LRI_LRM_CS_MMIO;
		if (flags & 1) *regs |= MI_LRI_FORCE_POSTED;
		regs++;
		do {
			uint32_t offset = 0;
			uint8_t v;
			do {
				v = *data++;
				offset = offset << 7 | (v & 0x7f);
			} while (v & 0x80);
			regs[0] = base + (offset << 2);
			regs += 2;
		} while (--count);
	}
	*regs = MI_BATCH_BUFFER_END | 1;
}

static inline void xeLrcRoot(uint32_t *regs, uint64_t root, bool hasAsid, uint32_t asid) {
	regs[CTX_PDP0_UDW] = (uint32_t)(root >> 32);
	regs[CTX_PDP0_LDW] = (uint32_t)root;
	if (hasAsid) regs[CTX_ASID] = asid;
}
