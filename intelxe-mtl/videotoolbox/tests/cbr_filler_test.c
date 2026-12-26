// SPDX-License-Identifier: MIT
// Check the bytes a length-prefixed H.264/HEVC reader receives, including bounds.
#include "../encoder/vt_cbr.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
	static const uint8_t avc[] = {0x65, 0xb8, 0x80};
	static const uint8_t hevc[] = {0x26, 0x03, 0x80};
	static const uint8_t bad_temporal_id[] = {0x26, 0x00, 0x80};
	static const uint8_t pps[] = {0x68, 0x80};
	static uint8_t out[70003];
	const size_t lengths[] = {0, 1, 5, 6, 7, 8, 255, 260, 4096, 33366, 70000};
	for (int h = 0; h < 2; ++h) {
		for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; ++i) {
			const size_t n = lengths[i];
			memset(out, 0x55, sizeof out);
			const size_t written = vt_cbr_write_filler(out + 1, n, n, h, h ? hevc : avc, 3);
			assert(out[0] == 0x55 && out[n + 1] == 0x55);
			if (n < 6u + h) {
				assert(!written && out[1] == 0x55);
				continue;
			}
			assert(written == n);
			assert(((size_t)out[1] << 24 | out[2] << 16 | out[3] << 8 | out[4]) == n - 4);
			assert(out[5] == (h ? 0x4c : 0x0c));
			if (h) assert(out[6] == 3);
			for (size_t j = 6 + h; j < n; ++j) assert(out[j] == 0xff);
			assert(out[n] == 0x80);
		}
	}
	memset(out, 0x55, sizeof out);
	assert(!vt_cbr_write_filler(out, 9, 10, 0, avc, sizeof avc));
	assert(!vt_cbr_write_filler(out, 10, 10, 1, bad_temporal_id, sizeof bad_temporal_id));
	assert(!vt_cbr_write_filler(out, 10, 10, 0, pps, sizeof pps));
	assert(!vt_cbr_write_filler(out, 10, 10, 1, hevc, 1));
	assert(!vt_cbr_write_filler(out, SIZE_MAX, SIZE_MAX, 0, avc, sizeof avc));
	assert(out[0] == 0x55);
	puts("CBR filler: AVC and HEVC length, header, payload, trailing bits and bounds OK");
	return 0;
}
