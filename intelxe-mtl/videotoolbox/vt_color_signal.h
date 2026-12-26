// SPDX-License-Identifier: MIT
// H.273 code points and sample aspect ratio. No FFmpeg or framework dependencies.
#ifndef INTELXE_VT_COLOR_SIGNAL_H
#define INTELXE_VT_COLOR_SIGNAL_H

#include <stddef.h>
#include <stdint.h>
#include <vk_video/vulkan_video_codec_h264std.h>
#include <vk_video/vulkan_video_codec_h265std.h>
#include <vk_video/vulkan_video_codec_av1std.h>
#include <vk_video/vulkan_video_codec_vp9std.h>

typedef struct {
	int primaries, transfer, matrix;
	int sar_w, sar_h;
} VtColorSignal;

static inline VtColorSignal vt_signal_vui(int present, int p, int t, int m, unsigned idc, int w, int h) {
	// H.264 table E-1 / HEVC table E.1, including Extended_SAR.
	static const uint8_t sar[][2] = {
		{0,0}, {1,1}, {12,11}, {10,11}, {16,11}, {40,33}, {24,11}, {20,11}, {32,11},
		{80,33}, {18,11}, {15,11}, {64,33}, {160,99}, {4,3}, {3,2}, {2,1}
	};
	VtColorSignal s = { present ? p : 2, present ? t : 2, present ? m : 2, 0, 0 };
	if (idc < sizeof sar / sizeof *sar) { s.sar_w = sar[idc][0]; s.sar_h = sar[idc][1]; }
	else if (idc == 255 && w > 0 && h > 0) { s.sar_w = w; s.sar_h = h; }
	return s;
}

static inline VtColorSignal vt_signal_avc(const StdVideoH264SequenceParameterSetVui *v) {
	return vt_signal_vui(v->flags.color_description_present_flag, v->colour_primaries, v->transfer_characteristics,
	                     v->matrix_coefficients, v->flags.aspect_ratio_info_present_flag ? v->aspect_ratio_idc : 0,
	                     v->sar_width, v->sar_height);
}

static inline VtColorSignal vt_signal_hevc(const StdVideoH265SequenceParameterSetVui *v) {
	return vt_signal_vui(v->flags.colour_description_present_flag, v->colour_primaries, v->transfer_characteristics,
	                     v->matrix_coeffs, v->flags.aspect_ratio_info_present_flag ? v->aspect_ratio_idc : 0,
	                     v->sar_width, v->sar_height);
}

static inline VtColorSignal vt_signal_av1(const StdVideoAV1ColorConfig *c) {
	return vt_signal_vui(c->flags.color_description_present_flag, c->color_primaries, c->transfer_characteristics,
	                     c->matrix_coefficients, 0, 0, 0);
}

// A VP9 frame names a colour space, not a transfer characteristic. In particular,
// BT.2020 does not imply PQ. The three explicit vpcC fields take precedence.
static inline VtColorSignal vt_signal_vp9(int cs) {
	switch (cs) {
	case STD_VIDEO_VP9_COLOR_SPACE_BT_709: return (VtColorSignal){ 1, 2, 1, 0, 0 };
	case STD_VIDEO_VP9_COLOR_SPACE_BT_2020: return (VtColorSignal){ 9, 2, 9, 0, 0 };
	case STD_VIDEO_VP9_COLOR_SPACE_BT_601: return (VtColorSignal){ 2, 2, 6, 0, 0 };
	case STD_VIDEO_VP9_COLOR_SPACE_SMPTE_170: return (VtColorSignal){ 6, 2, 6, 0, 0 };
	case STD_VIDEO_VP9_COLOR_SPACE_SMPTE_240: return (VtColorSignal){ 7, 2, 7, 0, 0 };
	default: return (VtColorSignal){ 2, 2, 2, 0, 0 };
	}
}

static inline VtColorSignal vt_signal_vpcc(const uint8_t *c, size_t n) {
	if (!c || n < 12 || c[0] != 1) return (VtColorSignal){ 2, 2, 2, 0, 0 };
	return (VtColorSignal){ c[7], c[8], c[9], 0, 0 };
}

#endif
