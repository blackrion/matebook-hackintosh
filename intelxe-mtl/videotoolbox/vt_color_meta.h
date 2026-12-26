// SPDX-License-Identifier: MIT
// The CoreMedia extension and CoreVideo attachment keys below denote the same
// objects. Keep only this allow-list, never a sample's private atom dictionary.
#ifndef INTELXE_VT_COLOR_META_H
#define INTELXE_VT_COLOR_META_H

#include <VideoToolbox/VideoToolbox.h>
#include <math.h>
#include "vt_color_signal.h"
#include "vt_static_hdr.h"
#include "vt_vk_common.h"

enum { VT_PRIM, VT_TRC, VT_MATRIX, VT_PASP, VT_CLAP, VT_MDCV, VT_CLLI, VT_COLOR_COUNT };

static inline CFStringRef vt_color_key(int i) {
	const CFStringRef keys[] = { kCVImageBufferColorPrimariesKey, kCVImageBufferTransferFunctionKey,
		kCVImageBufferYCbCrMatrixKey, kCVImageBufferPixelAspectRatioKey, kCVImageBufferCleanApertureKey,
		kCVImageBufferMasteringDisplayColorVolumeKey, kCVImageBufferContentLightLevelInfoKey };
	return keys[i];
}

static inline CFStringRef vt_color_property(int i) {
	const CFStringRef keys[] = { kVTCompressionPropertyKey_ColorPrimaries, kVTCompressionPropertyKey_TransferFunction,
		kVTCompressionPropertyKey_YCbCrMatrix, kVTCompressionPropertyKey_PixelAspectRatio, kVTCompressionPropertyKey_CleanAperture,
		kVTCompressionPropertyKey_MasteringDisplayColorVolume, kVTCompressionPropertyKey_ContentLightLevelInfo };
	return keys[i];
}

static inline CFStringRef vt_color_property_key(CFStringRef property) {
	for (int i = 0; i < VT_COLOR_COUNT; i++) if (CFEqual(property, vt_color_property(i))) return vt_color_key(i);
	return NULL;
}

static inline CFMutableDictionaryRef vt_color_dict(void) {
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static inline int vt_color_spacing(CFDictionaryRef d, CFStringRef k) {
	CFNumberRef n = CFDictionaryGetValue(d, k);
	int value;
	return n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberIntType, &value) && value > 0 ? value : 0;
}

static inline int vt_color_valid(CFStringRef key, CFTypeRef v) {
	if (!v) return 0;
	const CFTypeID type = CFGetTypeID(v);
	if (CFEqual(key, vt_color_key(VT_MDCV))) return type == CFDataGetTypeID() && CFDataGetLength(v) == 24;
	if (CFEqual(key, vt_color_key(VT_CLLI))) return type == CFDataGetTypeID() && CFDataGetLength(v) == 4;
	if (CFEqual(key, vt_color_key(VT_PASP)))
		return type == CFDictionaryGetTypeID() && vt_color_spacing(v, kCVImageBufferPixelAspectRatioHorizontalSpacingKey) &&
		       vt_color_spacing(v, kCVImageBufferPixelAspectRatioVerticalSpacingKey);
	if (CFEqual(key, vt_color_key(VT_CLAP))) {
		if (type != CFDictionaryGetTypeID()) return 0;
		const CFStringRef fields[] = { kCVImageBufferCleanApertureWidthKey, kCVImageBufferCleanApertureHeightKey,
			kCVImageBufferCleanApertureHorizontalOffsetKey, kCVImageBufferCleanApertureVerticalOffsetKey };
		for (int i = 0; i < 4; i++) {
			CFNumberRef n = CFDictionaryGetValue(v, fields[i]);
			double x;
			if (!n || CFGetTypeID(n) != CFNumberGetTypeID() || !CFNumberGetValue(n, kCFNumberDoubleType, &x) ||
			    !isfinite(x) || (i < 2 && x <= 0)) return 0;
		}
		return 1;
	}
	return type == CFStringGetTypeID() && CFStringGetLength(v) > 0;
}

static inline void vt_color_add_sar(CFMutableDictionaryRef d, int w, int h) {
	if (w <= 0 || h <= 0 || CFDictionaryContainsKey(d, vt_color_key(VT_PASP))) return;
	const void *keys[] = { kCVImageBufferPixelAspectRatioHorizontalSpacingKey, kCVImageBufferPixelAspectRatioVerticalSpacingKey };
	const void *values[] = { CFNumberCreate(NULL, kCFNumberIntType, &w), CFNumberCreate(NULL, kCFNumberIntType, &h) };
	CFDictionaryRef sar = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFDictionarySetValue(d, vt_color_key(VT_PASP), sar);
	CFRelease(sar); CFRelease(values[0]); CFRelease(values[1]);
}

static inline void vt_color_add_signal(CFMutableDictionaryRef d, VtColorSignal s) {
	const CFStringRef values[] = { CVColorPrimariesGetStringForIntegerCodePoint(s.primaries),
		CVTransferFunctionGetStringForIntegerCodePoint(s.transfer), CVYCbCrMatrixGetStringForIntegerCodePoint(s.matrix) };
	for (int i = 0; i < 3; i++)
		if (values[i] && !CFDictionaryContainsKey(d, vt_color_key(i))) CFDictionarySetValue(d, vt_color_key(i), values[i]);
	vt_color_add_sar(d, s.sar_w, s.sar_h);
}

static inline void vt_color_add_data(CFMutableDictionaryRef d, CFStringRef key, const uint8_t *p, int n) {
	if (CFDictionaryContainsKey(d, key)) return;
	CFDataRef data = CFDataCreate(NULL, p, n);
	if (data) { CFDictionarySetValue(d, key, data); CFRelease(data); }
}

// Per decoder. The format description is owned by the session. Cache immutable
// values for identical frames, including when a pixel buffer is emitted later.
typedef struct {
	FourCharCode codec;
	unsigned length_size;
	VtColorSignal vpcc, last;
	VtStaticHDR config, stream, pending, last_hdr;
	CFDictionaryRef attachments;
} VtDecoderColor;

static inline void vt_color_reset(VtDecoderColor *c) {
	if (c->attachments) CFRelease(c->attachments);
	*c = (VtDecoderColor){0};
}

static inline void vt_color_start(VtDecoderColor *c, FourCharCode codec, const uint8_t *cfg, size_t n) {
	vt_color_reset(c);
	c->codec = codec;
	if (codec == 'vp09') c->vpcc = vt_signal_vpcc(cfg, n);
	else if (codec == 'av01' && n >= 4 && cfg[0] == 0x81) vt_hdr_obus(&c->config, cfg + 4, n - 4);
	else if (codec == 'avc1' && n >= 7) c->length_size = (cfg[4] & 3) + 1;
	else if ((codec == 'hvc1' || codec == 'hev1') && n >= 23) {
		c->length_size = (cfg[21] & 3) + 1;
		vt_hdr_hvcc(&c->config, cfg, n);
	}
	c->stream = c->config;
}

static inline void vt_color_flush(VtDecoderColor *c) {
	c->stream = c->config;
	c->pending = (VtStaticHDR){0};
}

static inline void vt_color_sample(VtDecoderColor *c, const uint8_t *data, size_t n) {
	if (!c->length_size && c->codec != 'av01') return;
	// Static SEI persists within a sequence. Retain a standalone prefix SEI
	// for its next picture, even when that picture starts another sequence.
	unsigned flags = vt_hdr_sample(&c->pending, c->codec != 'avc1', c->length_size, data, n);
	if (flags & VT_HDR_SEQUENCE) c->stream = c->config;
	vt_hdr_merge(&c->stream, &c->pending);
	if (flags & VT_HDR_PICTURE) c->pending = (VtStaticHDR){0};
}

// A known container range wins. Keep an unknown range unresolved until a frame
// actually signals one. A later SPS may change it when there was no override.
static inline int vt_color_range(CMFormatDescriptionRef fd, int vp9_range) {
	CFTypeRef v = CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_FullRangeVideo);
	return v && CFGetTypeID(v) == CFBooleanGetTypeID() ? CFBooleanGetValue(v) : vp9_range;
}

static inline void vt_color_attach(VtDecoderColor *c, CMFormatDescriptionRef fd, VtColorSignal s, CVPixelBufferRef pb) {
	if (!c->attachments || memcmp(&c->last, &s, sizeof s) || memcmp(&c->last_hdr, &c->stream, sizeof c->stream)) {
		CFMutableDictionaryRef d = vt_color_dict();
		if (!d) return;
		for (int i = 0; i < VT_COLOR_COUNT; i++) {
			CFStringRef key = vt_color_key(i);
			CFTypeRef value = CMFormatDescriptionGetExtension(fd, key);
			if (vt_color_valid(key, value)) CFDictionarySetValue(d, key, value);
		}
		if (c->codec == 'vp09') vt_color_add_signal(d, c->vpcc);
		vt_color_add_signal(d, s);
		if (c->stream.has_mdcv) vt_color_add_data(d, vt_color_key(VT_MDCV), c->stream.mdcv, 24);
		if (c->stream.has_clli) vt_color_add_data(d, vt_color_key(VT_CLLI), c->stream.clli, 4);
		CFTypeRef icc = CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_ICCProfile);
		if (icc && CFGetTypeID(icc) == CFDataGetTypeID()) CFDictionarySetValue(d, kCVImageBufferICCProfileKey, icc);
		CGColorSpaceRef space = CVImageBufferCreateColorSpaceFromAttachments(d);
		if (space) { CFDictionarySetValue(d, kCVImageBufferCGColorSpaceKey, space); CFRelease(space); }
		if (c->attachments) CFRelease(c->attachments);
		c->attachments = d;
		c->last = s;
		c->last_hdr = c->stream;
	}
	// A reused buffer may still have a former stream's static metadata.
	for (int i = 0; i < VT_COLOR_COUNT; i++)
		if (!CFDictionaryContainsKey(c->attachments, vt_color_key(i))) CVBufferRemoveAttachment(pb, vt_color_key(i));
	if (!CFDictionaryContainsKey(c->attachments, kCVImageBufferCGColorSpaceKey)) CVBufferRemoveAttachment(pb, kCVImageBufferCGColorSpaceKey);
	if (!CFDictionaryContainsKey(c->attachments, kCVImageBufferICCProfileKey)) CVBufferRemoveAttachment(pb, kCVImageBufferICCProfileKey);
	CVBufferSetAttachments(pb, c->attachments, kCVAttachmentMode_ShouldPropagate);
}

// Per encoder. The client's explicit properties outlive a codec reopen, while
// the first input buffer's propagated attachments apply only to this open.
typedef struct {
	CFMutableDictionaryRef properties;
	CFDictionaryRef extensions;
	VtStaticHDR hdr;
	int disable_hdr;
} VtEncoderColor;

static inline void vt_color_close(VtEncoderColor *c) {
	if (c->extensions) CFRelease(c->extensions);
	c->extensions = NULL;
	c->hdr = (VtStaticHDR){0};
}

static inline void vt_color_free(VtEncoderColor *c) {
	vt_color_close(c);
	if (c->properties) CFRelease(c->properties);
	*c = (VtEncoderColor){0};
}

static inline OSStatus vt_color_set(VtEncoderColor *c, CFStringRef property, CFTypeRef v) {
	if (CFEqual(property, kVTCompressionPropertyKey_HDRMetadataInsertionMode)) {
		if (v && !CFEqual(v, kVTHDRMetadataInsertionMode_Auto) && !CFEqual(v, kVTHDRMetadataInsertionMode_None))
			return kVTPropertyNotSupportedErr;
		c->disable_hdr = v && CFEqual(v, kVTHDRMetadataInsertionMode_None);
		return noErr;
	}
	CFStringRef key = vt_color_property_key(property);
	if (!key || (v && !vt_color_valid(key, v))) return kVTPropertyNotSupportedErr;
	if (!c->properties) c->properties = vt_color_dict();
	if (!c->properties) return kVTAllocationFailedErr;
	// Explicit NULL for geometry means square pixels / the full image, even
	// when a source buffer carries different geometry.
	if (!v && (CFEqual(key, vt_color_key(VT_PASP)) || CFEqual(key, vt_color_key(VT_CLAP))))
		CFDictionarySetValue(c->properties, key, kCFNull);
	else if (v) {
		CFTypeRef copy = CFPropertyListCreateDeepCopy(NULL, v, kCFPropertyListImmutable);
		if (!copy) return kVTPropertyNotSupportedErr;
		CFDictionarySetValue(c->properties, key, copy);
		CFRelease(copy);
	} else CFDictionaryRemoveValue(c->properties, key);
	return noErr;
}

static inline OSStatus vt_color_copy(const VtEncoderColor *c, CFStringRef property, CFTypeRef *out) {
	if (CFEqual(property, kVTCompressionPropertyKey_HDRMetadataInsertionMode)) {
		*out = CFRetain(c->disable_hdr ? kVTHDRMetadataInsertionMode_None : kVTHDRMetadataInsertionMode_Auto);
		return noErr;
	}
	CFStringRef key = vt_color_property_key(property);
	if (!key) return kVTPropertyNotSupportedErr;
	CFTypeRef v = c->properties ? CFDictionaryGetValue(c->properties, key) : NULL;
	*out = v && v != kCFNull ? CFRetain(v) : NULL;
	return noErr;
}

static inline void vt_color_advertise(CFMutableDictionaryRef d, CFDictionaryRef rw) {
	for (int i = 0; i < VT_COLOR_COUNT; i++) CFDictionarySetValue(d, vt_color_property(i), rw);
	CFDictionarySetValue(d, kVTCompressionPropertyKey_HDRMetadataInsertionMode, rw);
}

static inline int vt_color_open(VtEncoderColor *c, CVPixelBufferRef pb) {
	vt_color_close(c);
	CFMutableDictionaryRef ext = vt_color_dict();
	if (!ext) return 0;
	CFDictionaryRef src = CVBufferCopyAttachments(pb, kCVAttachmentMode_ShouldPropagate);
	for (int i = 0; i < VT_COLOR_COUNT; i++) {
		CFStringRef key = vt_color_key(i);
		CFTypeRef v = c->properties ? CFDictionaryGetValue(c->properties, key) : NULL;
		if (!v && src) v = CFDictionaryGetValue(src, key);
		if (vt_color_valid(key, v)) CFDictionarySetValue(ext, key, v);
	}
	if (src) CFRelease(src);
	if (vt_cv_pixel_format_is_full_range(CVPixelBufferGetPixelFormatType(pb)))
		CFDictionarySetValue(ext, kCMFormatDescriptionExtension_FullRangeVideo, kCFBooleanTrue);
	// A producer can recycle the input and mutate its attachment values as
	// soon as it is released. The codec and its output description must agree.
	c->extensions = CFPropertyListCreateDeepCopy(NULL, ext, kCFPropertyListImmutable);
	CFRelease(ext);
	if (!c->extensions) return 0;
	CFDataRef mdcv = CFDictionaryGetValue(c->extensions, vt_color_key(VT_MDCV));
	CFDataRef clli = CFDictionaryGetValue(c->extensions, vt_color_key(VT_CLLI));
	if (!c->disable_hdr) {
		if (mdcv) { memcpy(c->hdr.mdcv, CFDataGetBytePtr(mdcv), 24); c->hdr.has_mdcv = 1; }
		if (clli) { memcpy(c->hdr.clli, CFDataGetBytePtr(clli), 4); c->hdr.has_clli = 1; }
	}
	return 1;
}

static inline VtColorSignal vt_color_encode_signal(const VtEncoderColor *c) {
	CFDictionaryRef e = c->extensions;
	CFDictionaryRef sar = CFDictionaryGetValue(e, vt_color_key(VT_PASP));
	return (VtColorSignal){
		CVColorPrimariesGetIntegerCodePointForString(CFDictionaryGetValue(e, vt_color_key(VT_PRIM))),
		CVTransferFunctionGetIntegerCodePointForString(CFDictionaryGetValue(e, vt_color_key(VT_TRC))),
		CVYCbCrMatrixGetIntegerCodePointForString(CFDictionaryGetValue(e, vt_color_key(VT_MATRIX))),
		sar ? vt_color_spacing(sar, kCVImageBufferPixelAspectRatioHorizontalSpacingKey) : 0,
		sar ? vt_color_spacing(sar, kCVImageBufferPixelAspectRatioVerticalSpacingKey) : 0 };
}

static inline void vt_color_overlay(const void *key, const void *value, void *dst) {
	CFDictionarySetValue(dst, key, value);
}

// AVC's parameter-set constructor has no extensions argument. Preserve its
// exact configuration atoms while adding all the presentation metadata.
static inline OSStatus vt_color_overlay_avc(CMVideoFormatDescriptionRef *fd, CMVideoDimensions dim, CFDictionaryRef ext) {
	if (!CFDictionaryGetCount(ext)) return noErr;
	CFMutableDictionaryRef all = CFDictionaryCreateMutableCopy(NULL, 0, CMFormatDescriptionGetExtensions(*fd));
	if (!all) return kVTAllocationFailedErr;
	CFDictionaryApplyFunction(ext, vt_color_overlay, all);
	CMVideoFormatDescriptionRef updated = NULL;
	OSStatus r = CMVideoFormatDescriptionCreate(NULL, 'avc1', dim.width, dim.height, all, &updated);
	CFRelease(all);
	if (!r) { CFRelease(*fd); *fd = updated; }
	return r;
}

#endif
