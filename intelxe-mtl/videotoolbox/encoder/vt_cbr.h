// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// Keep the byte budget the hardware actually produced. An Annex B zero run is
// not a NAL and must not follow a length-prefixed sample. Convert just the
// terminal padding of a CBR picture to one filler_data_rbsp() of the same size
// (H.264 type 12 / H.265 FD_NUT). No new rate estimate, no slice changes.
static inline size_t vt_cbr_write_filler(uint8_t *dst, size_t capacity, size_t padding,
                                        int hevc, const uint8_t *vcl, size_t vcl_size) {
	const size_t header = hevc ? 2 : 1;
	if (padding < 4 + header + 1 || padding > capacity || padding - 4 > UINT32_MAX ||
	    !dst || !vcl || vcl_size <= header || (vcl[0] & 0x80)) return 0;
	if (hevc) {
		if (((vcl[0] >> 1) & 63) > 31 || !(vcl[1] & 7)) return 0;
	} else {
		const unsigned type = vcl[0] & 31;
		if (type < 1 || type > 5) return 0;
	}
	const uint32_t size = (uint32_t)(padding - 4);
	dst[0] = size >> 24; dst[1] = size >> 16; dst[2] = size >> 8; dst[3] = size;
	if (hevc) {
		dst[4] = (38 << 1) | (vcl[0] & 1);
		dst[5] = vcl[1];  // same nuh_layer_id and temporal_id_plus1 as the picture
	} else {
		dst[4] = 12;  // nal_ref_idc = 0
	}
	memset(dst + 4 + header, 0xff, padding - 4 - header - 1);
	dst[padding - 1] = 0x80;  // rbsp_trailing_bits()
	return padding;
}
