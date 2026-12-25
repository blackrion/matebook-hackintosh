// SPDX-License-Identifier: MIT
// Offline unit test (ASAN/UBSan-safe) for ISO-BMFF av1C generation (av1c_util.h) and direct AV1 parser roundtrip
// (vtdirect_av1.c), including Meteor Lake padded max_frame_height streams, timing_info_present_flag=1,
// reduced_still_picture_header=1, and malformed/truncated OBU rejection.
#include "av1c_util.h"
#include "vtdirect_av1.c"
#include <stdio.h>
#include <stdlib.h>

static int g_fail;
#define CHECK(cond) do { \
	if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail++; } \
} while (0)

typedef struct { uint8_t buf[64]; size_t bitpos; } BW;
static void bw_put(BW *w, uint32_t v, int bits) {
	for (int i = bits - 1; i >= 0; i--) {
		if ((v >> i) & 1u) w->buf[w->bitpos >> 3] |= (uint8_t)(1u << (7u - (w->bitpos & 7u)));
		w->bitpos++;
	}
}
static size_t bw_bytes(const BW *w) { return (w->bitpos + 7u) / 8u; }

static void test_mtl_av1_vulkan_seq_header(void) {
	// Real Sequence Header OBU emitted by FFmpeg av1_vulkan on Meteor Lake 8086:7D55 for 640x360 (max 640x384, 8-bit)
	static const uint8_t obu[] = {
		0x0a, 0x0b, 0x00, 0x00, 0x00, 0x04, 0xc4, 0xff, 0x7f, 0x00, 0x87, 0x00, 0x10
	};
	uint8_t av1c[64];
	const size_t n = vt_av1_build_av1c(obu, sizeof obu, 0, av1c, sizeof av1c);
	CHECK(n == 4u + sizeof obu);
	CHECK(av1c[0] == 0x81u);
	CHECK(av1c[1] == 0x00u);   // profile=0, level=0
	CHECK(av1c[2] == 0x0cu);   // tier=0, high_bitdepth=0, 4:2:0
	CHECK(av1c[3] == 0x00u);

	Av1dState st;
	av1d_init(&st);
	CHECK(av1d_parse_av1c(&st, av1c, n) == AV1D_NO_PICTURE);
	CHECK(st.have_seq == 1);
	CHECK(st.seq.std.seq_profile == 0);
	CHECK(st.seq.level[0] == 0);
	CHECK(st.seq.tier[0] == 0);
	CHECK(st.seq.std.max_frame_width_minus_1 + 1 == 640);
	CHECK(st.seq.std.max_frame_height_minus_1 + 1 == 384);
	CHECK(st.seq.bit_depth == 8);
	CHECK(st.seq.std.flags.film_grain_params_present == 0);
}

static void test_timing_info_and_high_tier_10bit(void) {
	// Synthetic sequence header with timing_info_present=1, equal_picture_interval=1 (uvlc=0),
	// decoder_model_info_present=0, initial_display_delay_present=1, op0 level=13 (>7) tier=1, 10-bit 1920x1088
	BW w = { { 0 }, 0 };
	bw_put(&w, 0, 3);          // seq_profile = 0 (Main)
	bw_put(&w, 0, 1);          // still_picture = 0
	bw_put(&w, 0, 1);          // reduced_still_picture_header = 0
	bw_put(&w, 1, 1);          // timing_info_present_flag = 1
	bw_put(&w, 1001, 32);      // num_units_in_display_tick
	bw_put(&w, 30000, 32);     // time_scale
	bw_put(&w, 1, 1);          // equal_picture_interval = 1
	bw_put(&w, 1, 1);          // num_ticks_per_picture_minus_1 = uvlc(0) -> '1'
	bw_put(&w, 0, 1);          // decoder_model_info_present_flag = 0
	bw_put(&w, 1, 1);          // initial_display_delay_present_flag = 1
	bw_put(&w, 0, 5);          // operating_points_cnt_minus_1 = 0 (1 op)
	bw_put(&w, 0, 12);         // operating_point_idc[0] = 0
	bw_put(&w, 13, 5);         // seq_level_idx[0] = 13 (5.1)
	bw_put(&w, 1, 1);          // seq_tier[0] = 1 (High tier)
	bw_put(&w, 1, 1);          // initial_display_delay_present_for_this_op[0] = 1
	bw_put(&w, 2, 4);          // initial_display_delay_minus_1[0] = 2
	bw_put(&w, 10, 4);         // frame_width_bits_minus_1 = 10 (11 bits)
	bw_put(&w, 10, 4);         // frame_height_bits_minus_1 = 10 (11 bits)
	bw_put(&w, 1919, 11);      // max_frame_width_minus_1 = 1919
	bw_put(&w, 1087, 11);      // max_frame_height_minus_1 = 1087
	bw_put(&w, 0, 1);          // frame_id_numbers_present_flag = 0
	bw_put(&w, 0, 1);          // use_128x128_superblock = 0
	bw_put(&w, 1, 1);          // enable_filter_intra = 1
	bw_put(&w, 1, 1);          // enable_intra_edge_filter = 1
	bw_put(&w, 0, 1);          // enable_interintra_compound = 0
	bw_put(&w, 0, 1);          // enable_masked_compound = 0
	bw_put(&w, 0, 1);          // enable_warped_motion = 0
	bw_put(&w, 0, 1);          // enable_dual_filter = 0
	bw_put(&w, 1, 1);          // enable_order_hint = 1
	bw_put(&w, 0, 1);          // enable_jnt_comp = 0
	bw_put(&w, 0, 1);          // enable_ref_frame_mvs = 0
	bw_put(&w, 1, 1);          // seq_choose_screen_content_tools = 1
	bw_put(&w, 1, 1);          // seq_choose_integer_mv = 1
	bw_put(&w, 6, 3);          // order_hint_bits_minus_1 = 6
	bw_put(&w, 0, 1);          // enable_superres = 0
	bw_put(&w, 1, 1);          // enable_cdef = 1
	bw_put(&w, 0, 1);          // enable_restoration = 0
	bw_put(&w, 1, 1);          // high_bitdepth = 1 (10-bit)
	bw_put(&w, 0, 1);          // mono_chrome = 0
	bw_put(&w, 0, 1);          // color_description_present_flag = 0
	bw_put(&w, 0, 1);          // color_range = 0
	bw_put(&w, 0, 2);          // chroma_sample_position = 0
	bw_put(&w, 0, 1);          // separate_uv_delta_q = 0
	bw_put(&w, 0, 1);          // film_grain_params_present = 0
	bw_put(&w, 1, 1);          // trailing_one_bit

	const size_t shn = bw_bytes(&w);
	// Prepend a Temporal Delimiter OBU (0x12 0x00) before the Sequence Header OBU
	uint8_t stream[80];
	stream[0] = 0x12; stream[1] = 0x00;
	stream[2] = 0x0a; stream[3] = (uint8_t)shn;
	memcpy(stream + 4, w.buf, shn);

	uint8_t av1c[96];
	const size_t n = vt_av1_build_av1c(stream, 4u + shn, 1, av1c, sizeof av1c);
	CHECK(n == 4u + 2u + shn);
	CHECK(av1c[0] == 0x81u);
	CHECK(av1c[1] == 13u);     // profile=0, level=13
	CHECK(av1c[2] == (0x80u | 0x40u | 0x0cu));   // tier=1, high_bitdepth=1, 4:2:0
	CHECK(av1c[3] == 0x00u);

	Av1dState st;
	av1d_init(&st);
	CHECK(av1d_parse_av1c(&st, av1c, n) == AV1D_NO_PICTURE);
	CHECK(st.have_seq == 1);
	CHECK(st.seq.level[0] == 13);
	CHECK(st.seq.tier[0] == 1);
	CHECK(st.seq.bit_depth == 10);
	CHECK(st.seq.std.max_frame_width_minus_1 + 1 == 1920);
	CHECK(st.seq.std.max_frame_height_minus_1 + 1 == 1088);
	CHECK(st.seq.std.flags.timing_info_present_flag == 1);
}

static void test_reduced_still_and_malformed(void) {
	// reduced_still_picture_header = 1, profile = 0, level = 8 -> 000 1 1 01000 = 0x1a, 0x00
	static const uint8_t red_obu[] = { 0x0a, 0x02, 0x1a, 0x00 };
	uint8_t av1c[32];
	const size_t n = vt_av1_build_av1c(red_obu, sizeof red_obu, 0, av1c, sizeof av1c);
	CHECK(n == 4u + sizeof red_obu);
	CHECK(av1c[1] == 8u);
	CHECK((av1c[2] >> 7) == 0u);

	// Malformed: forbidden bit set, truncated leb128, truncated payload, non-seq OBU only, tiny output buffer
	static const uint8_t bad_forbid[] = { 0x8a, 0x01, 0x00 };
	static const uint8_t bad_trunc[]  = { 0x0a, 0x10, 0x00, 0x00 };
	static const uint8_t bad_leb[]    = { 0x0a, 0x80 };
	static const uint8_t only_td[]    = { 0x12, 0x00 };
	CHECK(vt_av1_build_av1c(bad_forbid, sizeof bad_forbid, 0, av1c, sizeof av1c) == 0);
	CHECK(vt_av1_build_av1c(bad_trunc, sizeof bad_trunc, 0, av1c, sizeof av1c) == 0);
	CHECK(vt_av1_build_av1c(bad_leb, sizeof bad_leb, 0, av1c, sizeof av1c) == 0);
	CHECK(vt_av1_build_av1c(only_td, sizeof only_td, 0, av1c, sizeof av1c) == 0);
	CHECK(vt_av1_build_av1c(red_obu, sizeof red_obu, 0, av1c, 6) == 0);
}

int main(void) {
	test_mtl_av1_vulkan_seq_header();
	test_timing_info_and_high_tier_10bit();
	test_reduced_still_and_malformed();
	if (g_fail) { fprintf(stderr, "av1c_parse_test: %d failure(s)\n", g_fail); return 1; }
	printf("av1c_parse_test: ok\n");
	return 0;
}
