// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// GEM_MMAP_OFFSET carries an IOKit type in bits 43:12 and a cache hint in bit 63.
#define INTELXE_MMAP_WC (1ULL << 63)
static inline uint64_t xeMmapOffset(uint32_t type, int wc) {
	return ((uint64_t)type << 12) | (wc ? INTELXE_MMAP_WC : 0);
}
static inline uint32_t xeMmapType(uint64_t offset) {
	return (uint32_t)((offset & ~INTELXE_MMAP_WC) >> 12);
}
