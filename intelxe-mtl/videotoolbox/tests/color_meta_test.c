// SPDX-License-Identifier: MIT
// Host-only. Real framework objects and codec configuration records from
// FFmpeg testsrc2 (x264 P3/sRGB and x265 PQ/HDR10 with 4:3 SAR, libaom, libvpx).
#include "../vt_color_meta.h"
#include "../vtdirect_h264.h"
#include "../vtdirect_hevc.h"
#include "../vtdirect_av1.h"
#include <assert.h>
#include <stdio.h>

static const uint8_t avcc[] = {
	0x01, 0x64, 0x00, 0x1e, 0xff, 0xe1, 0x00, 0x1e, 0x67, 0x64, 0x00, 0x1e, 0xac, 0xd9, 0x40, 0xa0,
	0x2f, 0xf9, 0x70, 0xe6, 0xe1, 0x81, 0xa0, 0x28, 0x00, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x03,
	0x01, 0xe0, 0x78, 0xb1, 0x6c, 0xb0, 0x01, 0x00, 0x04, 0x68, 0xef, 0x8f, 0xcb, 0xfd, 0xf8, 0xf8,
	0x00,
};
static const uint8_t hvcc[] = {
	0x01, 0x02, 0x20, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f, 0xf0, 0x00, 0xfc,
	0xfd, 0xfa, 0xfa, 0x00, 0x00, 0x0f, 0x04, 0xa0, 0x00, 0x01, 0x00, 0x18, 0x40, 0x01, 0x0c, 0x01,
	0xff, 0xff, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
	0x3f, 0x95, 0x94, 0x09, 0xa1, 0x00, 0x01, 0x00, 0x2f, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00,
	0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x3f, 0xa0, 0x05, 0x02, 0x01, 0x71,
	0xf2, 0xb6, 0x59, 0x59, 0x52, 0x93, 0x0b, 0xc3, 0x9a, 0x84, 0x88, 0x04, 0x82, 0x00, 0x00, 0x03,
	0x00, 0x02, 0x00, 0x00, 0x03, 0x00, 0x3c, 0x10, 0xa2, 0x00, 0x01, 0x00, 0x06, 0x44, 0x01, 0xc0,
	0x73, 0xc1, 0x89, 0x27, 0x00, 0x02, 0x00, 0x09, 0x4e, 0x01, 0x90, 0x04, 0x03, 0xe8, 0x01, 0x90,
	0x80, 0x00, 0x1e, 0x4e, 0x01, 0x89, 0x18, 0x33, 0xc2, 0x86, 0xc4, 0x1d, 0x4c, 0x0b, 0xb8, 0x84,
	0xd0, 0x3e, 0x80, 0x3d, 0x13, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x03, 0x00, 0x32,
	0x80,
};
static const uint8_t av1c[] = {
	0x81, 0x08, 0x4c, 0x00, 0x0a, 0x0e, 0x00, 0x00, 0x00, 0x42, 0xab, 0xbf, 0xc3, 0x77, 0x6a, 0x65,
	0x42, 0x44, 0x02, 0x41,
};
static const uint8_t vpcc[] = {
	0x01, 0x00, 0x00, 0x00, 0x02, 0x28, 0xa2, 0x09, 0x10, 0x09, 0x00, 0x00,
};

static const uint8_t mdcv[] = {
	0x33,0xc2,0x86,0xc4,0x1d,0x4c,0x0b,0xb8,0x84,0xd0,0x3e,0x80,
	0x3d,0x13,0x40,0x42,0x00,0x98,0x96,0x80,0x00,0x00,0x00,0x32
};
static const uint8_t clli[] = { 0x03,0xe8,0x01,0x90 };
static const uint8_t av1_mdcv[] = {
	0xae,0x14,0x51,0xec,0x43,0xd7,0xb0,0xa4,0x26,0x66,0x0f,0x5c,
	0x50,0x0d,0x54,0x39,0x00,0x03,0xe8,0x00,0x00,0x00,0x00,0x52
};

static CVPixelBufferRef pixels(OSType fmt) {
	CVPixelBufferRef pb = NULL;
	assert(CVPixelBufferCreate(NULL, 640, 360, fmt, NULL, &pb) == kCVReturnSuccess);
	assert(CVPixelBufferGetPixelFormatType(pb) == fmt && CVPixelBufferGetPlaneCount(pb) == 2);
	return pb;
}

static CMVideoFormatDescriptionRef description(OSType codec, CFDictionaryRef ext) {
	CMVideoFormatDescriptionRef fd = NULL;
	assert(!CMVideoFormatDescriptionCreate(NULL, codec, 640, 360, ext, &fd));
	return fd;
}

static void check(CVPixelBufferRef pb, CFStringRef key, CFTypeRef expected) {
	CVAttachmentMode mode;
	CFTypeRef v = CVBufferCopyAttachment(pb, key, &mode);
	if (expected) assert(v && CFEqual(v, expected) && mode == kCVAttachmentMode_ShouldPropagate);
	else assert(!v);
	if (v) CFRelease(v);
}

static void test_signal(void) {
	H264DState avc;
	h264d_init(&avc, 4);
	assert(h264d_parse_avcc(&avc, avcc, sizeof avcc) == H264D_NO_PICTURE);
	const H264DSps *h = &avc.sps[avc.last_sps];
	VtColorSignal p3 = vt_signal_avc(&h->vui);
	assert(h->full_range == 1 && p3.primaries == 12 && p3.transfer == 13 && p3.matrix == 1);
	assert(p3.sar_w == 4 && p3.sar_h == 3);
	h264d_free(&avc);

	HevcDState hevc;
	hevcd_init(&hevc, 4);
	assert(hevcd_parse_hvcc(&hevc, hvcc, sizeof hvcc) == HEVCD_NO_PICTURE);
	const HevcDSps *v = hevc.sps[hevc.last_sps];
	VtColorSignal pq = vt_signal_hevc(&v->vui);
	assert(v->full_range == 0 && pq.primaries == 9 && pq.transfer == 16 && pq.matrix == 9);
	assert(pq.sar_w == 4 && pq.sar_h == 3);
	hevcd_free(&hevc);

	Av1dState av;
	av1d_init(&av);
	assert(av1d_parse_av1c(&av, av1c, sizeof av1c) == AV1D_NO_PICTURE);
	VtColorSignal a = vt_signal_av1(&av.seq.color);
	assert(a.primaries == 9 && a.transfer == 16 && a.matrix == 9);
	assert(vt_signal_vpcc(vpcc, sizeof vpcc).transfer == 16);
	assert(vt_signal_vpcc(vpcc, 9).transfer == 2);
	assert(vt_signal_vp9(STD_VIDEO_VP9_COLOR_SPACE_BT_2020).transfer == 2);
	assert(vt_signal_vp9(STD_VIDEO_VP9_COLOR_SPACE_BT_709).matrix == 1);
	assert(vt_signal_vui(0, 1, 1, 1, 255, 12, 17).sar_h == 17);
	assert(!vt_signal_vui(0, 1, 1, 1, 255, 0, 1).sar_h);
	assert(!vt_signal_vui(0, 1, 1, 1, 99, 12, 17).sar_w);
}

static void test_hdr(void) {
	VtStaticHDR src = {0};
	vt_hdr_hvcc(&src, hvcc, sizeof hvcc);
	assert(src.has_clli && !memcmp(src.clli, clli, 4));
	assert(src.has_mdcv && !memcmp(src.mdcv, mdcv, 24));
	uint8_t buf[VT_HDR_MAX_PREFIX];
	for (int hevc = 0; hevc <= 1; hevc++) {
		size_t n = vt_hdr_write_sei(&src, hevc, buf);
		assert(n <= sizeof buf && n == buf[3] + 4u);
		for (int ls = 1; ls <= 4; ls *= 2) {
			VtStaticHDR got = {0};
			vt_hdr_sample(&got, hevc, ls, buf + 4 - ls, n - 4 + ls);
			assert(!memcmp(&got, &src, sizeof got));
		}
		for (size_t cut = 0; cut < n; cut++) {
			VtStaticHDR got = {0};
			vt_hdr_sample(&got, hevc, 4, buf, cut);
			assert(!got.has_mdcv && !got.has_clli);
		}
	}
	VtStaticHDR zero = { .has_mdcv = 1, .has_clli = 1 }, got = {0};
	size_t n = vt_hdr_write_sei(&zero, 1, buf);
	vt_hdr_sample(&got, 1, 4, buf, n);
	assert(!memcmp(&got, &zero, sizeof got)); // long runs of prevention bytes
	n = vt_hdr_write_obus(&src, buf);
	assert(n == 36 && !memcmp(buf + 11, av1_mdcv, 24));
	uint8_t bare[sizeof av1c - 5], config[sizeof av1c + VT_HDR_MAX_PREFIX];
	bare[0] = av1c[4] & ~2;
	memcpy(bare + 1, av1c + 6, sizeof av1c - 6);
	assert(!vt_av1_build_av1c(bare, sizeof bare, 1, config, sizeof av1c - 1));
	assert(vt_av1_build_av1c(bare, sizeof bare, 1, config, sizeof config) == sizeof av1c);
	assert(!memcmp(config, av1c, sizeof av1c));
	memcpy(config + sizeof av1c, buf, n);
	VtDecoderColor color = {0};
	vt_color_start(&color, 'av01', config, sizeof av1c + n);
	assert(!memcmp(&color.stream, &src, sizeof src));
	vt_color_reset(&color);
	got = (VtStaticHDR){0};
	vt_hdr_obus(&got, buf, n);
	assert(!memcmp(&got, &src, sizeof got));
	for (size_t cut = 0; cut < n; cut++) {
		got = (VtStaticHDR){0};
		vt_hdr_obus(&got, buf, cut);
		assert(!got.has_mdcv);
	}
	for (size_t cut = 0; cut < sizeof hvcc; cut++) {
		got = (VtStaticHDR){0};
		vt_hdr_hvcc(&got, hvcc, cut);
		assert(!got.has_mdcv);
	}
	const uint8_t bad_sei[] = { 0x4e,1,144,4,0,0,3,7,0x80 };
	const uint8_t bad_obu[] = { 0x2a,0xff,0xff,0xff,0xff,0x7f };
	got = (VtStaticHDR){0};
	vt_hdr_nal(&got, 1, bad_sei, sizeof bad_sei);
	vt_hdr_obus(&got, bad_obu, sizeof bad_obu);
	assert(!got.has_mdcv && !got.has_clli);
}

static void test_decoder(void) {
	assert(vt_cv_supports_420_depth(8, 8) && vt_cv_supports_420_depth(10, 10));
	assert(!vt_cv_supports_420_depth(9, 9) && !vt_cv_supports_420_depth(10, 8) && !vt_cv_supports_420_depth(12, 12));
	const OSType fmts[] = { '420v', '420f', 'x420', 'xf20' };
	for (int i = 0; i < 4; i++) {
		assert(vt_cv_pixel_format_420(i / 2, i % 2) == fmts[i]);
		assert(vt_cv_pixel_format_from_vk_format(vt_vk_format_from_cv_pixel_format(fmts[i]), i % 2) == fmts[i]);
		assert(vt_cv_pixel_format_plane_texel_bytes(fmts[i], 1) == (i >= 2 ? 4 : 2));
	}
	VtDecoderColor c = {0};
	CVPixelBufferRef pb = pixels('x420');
	CFDataRef md = CFDataCreate(NULL, mdcv, 24), cl = CFDataCreate(NULL, clli, 4);
	CMVideoFormatDescriptionRef fd = description('hvc1', NULL);
	assert(vt_color_range(fd, -1) == -1 && vt_color_range(fd, 1) == 1);
	vt_color_start(&c, 'hvc1', hvcc, sizeof hvcc);
	VtColorSignal pq = { 9, 16, 9, 4, 3 };
	vt_color_attach(&c, fd, pq, pb);
	CFDictionaryRef cached = c.attachments;
	vt_color_attach(&c, fd, pq, pb);
	assert(c.attachments == cached);
	check(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020);
	check(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ);
	check(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_2020);
	assert(CVImageBufferGetColorSpace(pb));
	check(pb, kCVImageBufferMasteringDisplayColorVolumeKey, md);
	check(pb, kCVImageBufferContentLightLevelInfoKey, cl);
	CFDictionaryRef sar = CVBufferCopyAttachment(pb, kCVImageBufferPixelAspectRatioKey, NULL);
	assert(sar && vt_color_spacing(sar, kCVImageBufferPixelAspectRatioHorizontalSpacingKey) == 4);
	CFRelease(sar);
	CFRelease(fd);

	CFMutableDictionaryRef ext = vt_color_dict();
	CFDictionarySetValue(ext, kCMFormatDescriptionExtension_FullRangeVideo, kCFBooleanFalse);
	CFDictionarySetValue(ext, kCMFormatDescriptionExtension_TransferFunction, kCVImageBufferTransferFunction_ITU_R_2100_HLG);
	CFDictionarySetValue(ext, kCMFormatDescriptionExtension_MasteringDisplayColorVolume, cl); // incorrect length
	fd = description('vp09', ext);
	assert(!vt_color_range(fd, 1));
	vt_color_start(&c, 'vp09', vpcc, sizeof vpcc);
	vt_color_attach(&c, fd, (VtColorSignal){1,1,1,0,0}, pb);
	check(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020);
	check(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_2100_HLG);
	check(pb, kCVImageBufferMasteringDisplayColorVolumeKey, NULL);
	check(pb, kCVImageBufferContentLightLevelInfoKey, NULL);
	check(pb, kCVImageBufferPixelAspectRatioKey, NULL);
	CFRelease(fd);
	CFRelease(ext);

	fd = description('avc1', NULL);
	vt_color_start(&c, 'avc1', avcc, sizeof avcc);
	const uint8_t sei[] = { 0,0,0,8,6,144,4,3,232,1,144,0x80 };
	const uint8_t idr[] = { 0,0,0,2,0x65,0x80 }, p[] = { 0,0,0,2,0x41,0x80 };
	vt_color_sample(&c, sei, sizeof sei);
	vt_color_sample(&c, idr, sizeof idr);
	vt_color_sample(&c, p, sizeof p);
	vt_color_attach(&c, fd, (VtColorSignal){12,13,1,0,0}, pb);
	check(pb, kCVImageBufferContentLightLevelInfoKey, cl);
	check(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_P3_D65);
	check(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_sRGB);
	vt_color_sample(&c, idr, sizeof idr);
	assert(!c.stream.has_clli);
	vt_color_sample(&c, sei, sizeof sei);
	vt_color_flush(&c);
	assert(!c.stream.has_clli && !c.pending.has_clli);
	vt_color_attach(&c, fd, (VtColorSignal){2,2,2,0,0}, pb);
	check(pb, kCVImageBufferContentLightLevelInfoKey, NULL);
	check(pb, kCVImageBufferTransferFunctionKey, NULL);
	check(pb, kCVImageBufferCGColorSpaceKey, NULL);
	vt_color_reset(&c);
	CFRelease(fd); CFRelease(md); CFRelease(cl); CVPixelBufferRelease(pb);
}

static void test_encoder(void) {
	VtEncoderColor c = {0};
	CVPixelBufferRef pb = pixels('xf20');
	CFMutableDictionaryRef props = vt_color_dict(), rw = vt_color_dict(), clap = vt_color_dict();
	vt_color_advertise(props, rw);
	assert(CFDictionaryGetCount(props) == VT_COLOR_COUNT + 1);
	CFRelease(props); CFRelease(rw);
	assert(!vt_color_valid(kCVImageBufferCleanApertureKey, clap));
	const CFStringRef fields[] = { kCVImageBufferCleanApertureWidthKey, kCVImageBufferCleanApertureHeightKey,
		kCVImageBufferCleanApertureHorizontalOffsetKey, kCVImageBufferCleanApertureVerticalOffsetKey };
	const int values[] = { 632, 352, -1, 2 };
	for (int i = 0; i < 4; i++) {
		CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &values[i]);
		CFDictionarySetValue(clap, fields[i], n); CFRelease(n);
	}
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_CleanAperture, clap));
	CFTypeRef copy = NULL;
	assert(!vt_color_copy(&c, kVTCompressionPropertyKey_CleanAperture, &copy) && CFEqual(copy, clap));
	CFDictionaryRemoveAllValues(clap);
	assert(CFDictionaryGetCount(copy) == 4);
	CFRelease(copy); CFRelease(clap);
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_2020));
	assert(vt_color_set(&c, kVTCompressionPropertyKey_ColorPrimaries, kCFBooleanTrue) == kVTPropertyNotSupportedErr);
	CFDataRef md = CFDataCreate(NULL, mdcv, 24), cl = CFDataCreate(NULL, clli, 4);
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_MasteringDisplayColorVolume, md));
	assert(vt_color_set(&c, kVTCompressionPropertyKey_MasteringDisplayColorVolume, cl) == kVTPropertyNotSupportedErr);
	assert(vt_color_set(&c, kVTCompressionPropertyKey_ContentLightLevelInfo, md) == kVTPropertyNotSupportedErr);
	CVBufferSetAttachment(pb, kCVImageBufferContentLightLevelInfoKey, cl, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_P3_D65, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldNotPropagate);
	CFMutableDictionaryRef geom = vt_color_dict();
	vt_color_add_sar(geom, 4, 3);
	CVBufferSetAttachments(pb, geom, kCVAttachmentMode_ShouldPropagate);
	CFRelease(geom);
	assert(vt_color_open(&c, pb));
	VtColorSignal s = vt_color_encode_signal(&c);
	assert(s.primaries == 9 && s.transfer == 16 && s.matrix == 2 && s.sar_w == 4 && s.sar_h == 3);
	assert(c.hdr.has_mdcv && c.hdr.has_clli);
	assert(!memcmp(c.hdr.mdcv, mdcv, 24) && !memcmp(c.hdr.clli, clli, 4));
	assert(CFDictionaryGetValue(c.extensions, kCMFormatDescriptionExtension_FullRangeVideo) == kCFBooleanTrue);

	const uint8_t *sets[] = { avcc + 8, avcc + 41 };
	const size_t sizes[] = { 30, 4 };
	CMVideoFormatDescriptionRef fd = NULL;
	assert(!CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, sets, sizes, 4, &fd));
	assert(!vt_color_overlay_avc(&fd, (CMVideoDimensions){640,360}, c.extensions));
	assert(CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms));
	assert(CFEqual(CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_MasteringDisplayColorVolume), md));
	assert(CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_CleanAperture));
	CFRelease(fd);
	const uint8_t *hsets[] = { hvcc + 28, hvcc + 57, hvcc + 109 };
	const size_t hsizes[] = { 24, 47, 6 };
	fd = NULL;
	assert(!CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, 3, hsets, hsizes, 4, c.extensions, &fd));
	assert(CFEqual(CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_MasteringDisplayColorVolume), md));
	assert(CFEqual(CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_ContentLightLevelInfo), cl));
	assert(CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_PixelAspectRatio));
	CFRelease(fd);
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_PixelAspectRatio, NULL));
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_HDRMetadataInsertionMode, kVTHDRMetadataInsertionMode_None));
	assert(vt_color_open(&c, pb));
	assert(!vt_color_encode_signal(&c).sar_w && !c.hdr.has_clli && !c.hdr.has_mdcv);
	assert(CFEqual(CFDictionaryGetValue(c.extensions, kCMFormatDescriptionExtension_ContentLightLevelInfo), cl));
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_HDRMetadataInsertionMode, kVTHDRMetadataInsertionMode_Auto));
	assert(!vt_color_set(&c, kVTCompressionPropertyKey_ColorPrimaries, NULL));
	assert(vt_color_open(&c, pb));
	assert(vt_color_encode_signal(&c).primaries == 12);
	CFMutableDataRef transient = CFDataCreateMutableCopy(NULL, 0, cl);
	CVBufferSetAttachment(pb, kCVImageBufferContentLightLevelInfoKey, transient, kCVAttachmentMode_ShouldPropagate);
	assert(vt_color_open(&c, pb));
	CFDataSetLength(transient, 0);
	assert(CFEqual(CFDictionaryGetValue(c.extensions, kCMFormatDescriptionExtension_ContentLightLevelInfo), cl));
	CFRelease(transient);
	vt_color_free(&c);
	CFRelease(md); CFRelease(cl); CVPixelBufferRelease(pb);
}

int main(void) {
	test_signal();
	test_hdr();
	test_decoder();
	test_encoder();
	puts("VideoToolbox color, range, aspect ratio and static HDR OK");
	return 0;
}
