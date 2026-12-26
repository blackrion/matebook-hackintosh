// SPDX-License-Identifier: MIT
// CoreMedia accepts one-, two- and four-byte NAL lengths for AVC and HEVC.
#include "../vtdirect_h264.h"
#include "../vtdirect_hevc.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
	H264DState h;
	HevcDState v;
	H264DPicture hp;
	HevcDPicture vp;
	uint8_t avcc[7] = { 1, 100, 0, 40, 0xfe, 0xe0, 0 };
	uint8_t hvcc[23] = { [0] = 1, [21] = 0xfe };
	const uint8_t avc[] = { 0, 0, 0, 2, 0x65, 0x80 };
	const uint8_t hevc[] = { 0, 0, 0, 3, 0x26, 1, 0x80 };
	uint8_t out[16];
	h264d_init(&h, 4);
	hevcd_init(&v, 4);
	assert(h264d_parse_avcc(&h, avcc, sizeof avcc) == H264D_ERROR);
	assert(hevcd_parse_hvcc(&v, hvcc, sizeof hvcc) == HEVCD_ERROR);
	assert(h.nal_length_size == 4 && v.nal_length_size == 4);
	for (int n = 1; n <= 4; n *= 2) {
		avcc[4] = hvcc[21] = 0xfc | (n - 1);
		assert(h264d_parse_avcc(&h, avcc, sizeof avcc) == H264D_NO_PICTURE);
		assert(hevcd_parse_hvcc(&v, hvcc, sizeof hvcc) == HEVCD_NO_PICTURE);
		assert(h264d_bitstream_size(&h, avc + 4 - n, n + 2) == 5);
		assert(hevcd_bitstream_size(&v, hevc + 4 - n, n + 3) == 6);
		assert(!h264d_bitstream_size(&h, avc + 4 - n, n + 1));
		assert(!hevcd_bitstream_size(&v, hevc + 4 - n, n + 2));
	}
	h264d_free(&h);
	hevcd_free(&v);
	const int invalid[] = { 0, -1, 3, 5 };
	for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
		h264d_init(&h, invalid[i]);
		hevcd_init(&v, invalid[i]);
		assert(!h264d_bitstream_size(&h, avc, sizeof avc));
		assert(!hevcd_bitstream_size(&v, hevc, sizeof hevc));
		assert(h264d_parse_sample(&h, avc, sizeof avc, out, sizeof out, &hp) == H264D_ERROR);
		assert(hevcd_parse_sample(&v, hevc, sizeof hevc, out, sizeof out, &vp) == HEVCD_ERROR);
		h264d_free(&h);
		hevcd_free(&v);
	}
	puts("AVC/HEVC NAL lengths OK");
	return 0;
}
