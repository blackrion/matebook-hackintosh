// SPDX-License-Identifier: MIT
// Static HDR metadata in CoreMedia's big-endian SEI payload representation.
// Never scan the video payload for start codes: samples carry lengths or OBU sizes.
#ifndef INTELXE_VT_STATIC_HDR_H
#define INTELXE_VT_STATIC_HDR_H

#include "av1c_util.h"

typedef struct {
	uint8_t mdcv[24], clli[4];
	uint8_t has_mdcv, has_clli;
} VtStaticHDR;

enum { VT_HDR_SEQUENCE = 1, VT_HDR_PICTURE = 2 };

static inline void vt_hdr_merge(VtStaticHDR *dst, const VtStaticHDR *src) {
	if (src->has_mdcv) { memcpy(dst->mdcv, src->mdcv, 24); dst->has_mdcv = 1; }
	if (src->has_clli) { memcpy(dst->clli, src->clli, 4); dst->has_clli = 1; }
}

typedef struct {
	const uint8_t *p, *end;
	unsigned zeros;
} VtSeiReader;

static inline int vt_sei_byte(VtSeiReader *r) {
	if (r->p == r->end) return -1;
	int b = *r->p++;
	if (r->zeros >= 2 && b == 3) {
		if (r->p == r->end || *r->p > 3) return -1;
		b = *r->p++;
		r->zeros = 0;
	}
	r->zeros = b ? 0 : r->zeros + 1;
	return b;
}

static inline int vt_sei_field(VtSeiReader *r, size_t *value) {
	*value = 0;
	int b;
	do {
		b = vt_sei_byte(r);
		if (b < 0 || *value > SIZE_MAX - (unsigned)b) return 0;
		*value += b;
	} while (b == 255);
	return 1;
}

static inline void vt_hdr_nal(VtStaticHDR *hdr, int hevc, const uint8_t *p, size_t n) {
	const size_t head = hevc ? 2 : 1;
	if (n <= head || (p[0] & 0x80)) return;
	if (hevc) {
		const int type = (p[0] >> 1) & 63;
		if ((type != 39 && type != 40) || (p[0] & 1) || (p[1] >> 3) || !(p[1] & 7)) return;
	} else if ((p[0] & 31) != 6) return;
	VtSeiReader r = { p + head, p + n, 0 };
	while (r.end - r.p > 1) {
		size_t type, size;
		if (!vt_sei_field(&r, &type) || !vt_sei_field(&r, &size) || size >= (size_t)(r.end - r.p)) return;
		uint8_t data[24];
		for (size_t i = 0; i < size; i++) {
			int b = vt_sei_byte(&r);
			if (b < 0) return;
			if (i < sizeof data) data[i] = (uint8_t)b;
		}
		if (r.p == r.end) return; // no rbsp_trailing_bits
		if (type == 137 && size == 24) { memcpy(hdr->mdcv, data, 24); hdr->has_mdcv = 1; }
		if (type == 144 && size == 4) { memcpy(hdr->clli, data, 4); hdr->has_clli = 1; }
	}
}

static inline void vt_hdr_hvcc(VtStaticHDR *hdr, const uint8_t *p, size_t n) {
	if (n < 23 || p[0] != 1) return;
	size_t off = 23;
	for (unsigned i = 0; i < p[22]; i++) {
		if (n - off < 3) return;
		unsigned count = (p[off+1] << 8) | p[off+2];
		off += 3;
		while (count--) {
			if (n - off < 2) return;
			size_t len = (p[off] << 8) | p[off+1];
			off += 2;
			if (len > n - off) return;
			vt_hdr_nal(hdr, 1, p + off, len);
			off += len;
		}
	}
}

// AV1 section 6.7: RGB in 0.16, maximum in 24.8 and minimum in 18.14.
// SEI uses GBR in units of 1/50000 and luminance in units of 1/10000 cd/m².
static inline int vt_hdr_convert_mdcv(uint8_t dst[24], const uint8_t src[24], int to_av1) {
	for (unsigned i = 0; i < 10; i++) {
		const unsigned from = i < 6 ? (i + (to_av1 ? 4 : 2)) % 6 : i;
		const unsigned len = i < 8 ? 2 : 4;
		const unsigned src_off = i < 8 ? 2 * from : 16 + (i - 8) * 4;
		const unsigned dst_off = i < 8 ? 2 * i : src_off;
		const unsigned a = i < 8 ? 65536 : i == 8 ? 256 : 16384, b = i < 8 ? 50000 : 10000;
		const unsigned num = to_av1 ? a : b, den = to_av1 ? b : a;
		uint64_t v = 0;
		for (unsigned j = 0; j < len; j++) v = v << 8 | src[src_off+j];
		v = (v * num + den / 2) / den;
		if (v > (len == 2 ? UINT16_MAX : UINT32_MAX)) return 0;
		for (unsigned j = 0; j < len; j++) dst[dst_off+len-1-j] = (uint8_t)(v >> (8 * j));
	}
	return 1;
}

static inline unsigned vt_hdr_obus(VtStaticHDR *hdr, const uint8_t *p, size_t n) {
	const uint8_t *end = p + n;
	unsigned flags = 0;
	while (p < end) {
		uint8_t head = *p++;
		if (head & 0x80) return flags;
		if (head & 4) { if (p == end) return flags; p++; }
		uint64_t len = (uint64_t)(end - p);
		if (head & 2) {
			size_t used = vt_av1_leb128(p, end, &len);
			if (!used || len > (uint64_t)(end - p) - used) return flags;
			p += used;
		}
		const unsigned obu = (head >> 3) & 15;
		if (obu == 1) flags |= VT_HDR_SEQUENCE;
		if (obu == 3 || obu == 6) flags |= VT_HDR_PICTURE;
		if (obu == 5 && len) {
			uint64_t type;
			size_t used = vt_av1_leb128(p, p + len, &type);
			if (used && p[len-1] == 0x80) {
				uint8_t buf[24];
				if (type == 1 && len == used + 5) { memcpy(hdr->clli, p + used, 4); hdr->has_clli = 1; }
				if (type == 2 && len == used + 25 && vt_hdr_convert_mdcv(buf, p + used, 0)) {
					memcpy(hdr->mdcv, buf, 24); hdr->has_mdcv = 1;
				}
			}
		}
		p += len;
	}
	return flags;
}

// nalu_size == 0 identifies an AV1 temporal unit.
static inline unsigned vt_hdr_sample(VtStaticHDR *hdr, int hevc, unsigned nalu_size, const uint8_t *p, size_t n) {
	if (!nalu_size) return vt_hdr_obus(hdr, p, n);
	if (nalu_size != 1 && nalu_size != 2 && nalu_size != 4) return 0;
	unsigned flags = 0;
	while (n >= nalu_size) {
		size_t len = 0;
		for (unsigned i = 0; i < nalu_size; i++) len = len << 8 | *p++;
		n -= nalu_size;
		if (len > n) return flags;
		if (hevc && len >= 2 && !(p[0] & 1) && !(p[1] >> 3)) {
			const unsigned t = (p[0] >> 1) & 63;
			if (t < 32) flags |= VT_HDR_PICTURE;
			if (t >= 16 && t <= 20) flags |= VT_HDR_SEQUENCE; // BLA or IDR
		} else if (!hevc && len) {
			const unsigned t = p[0] & 31;
			if (t == 1 || t == 5) flags |= VT_HDR_PICTURE;
			if (t == 5) flags |= VT_HDR_SEQUENCE;
		}
		vt_hdr_nal(hdr, hevc, p, len);
		p += len;
		n -= len;
	}
	return flags;
}

// At most 32 bytes of SEI messages, one stop byte, 16 prevention bytes,
// two header bytes and a four-byte length. The AV1 pair needs 36 bytes.
enum { VT_HDR_MAX_PREFIX = 64 };

static inline size_t vt_hdr_write_sei(const VtStaticHDR *hdr, int hevc, uint8_t out[VT_HDR_MAX_PREFIX]) {
	uint8_t rbsp[33];
	size_t n = 0;
	if (hdr->has_mdcv) { rbsp[n++] = 137; rbsp[n++] = 24; memcpy(rbsp + n, hdr->mdcv, 24); n += 24; }
	if (hdr->has_clli) { rbsp[n++] = 144; rbsp[n++] = 4; memcpy(rbsp + n, hdr->clli, 4); n += 4; }
	if (!n) return 0;
	rbsp[n++] = 0x80;
	size_t j = 4;
	if (hevc) { out[j++] = 39 << 1; out[j++] = 1; }
	else out[j++] = 6;
	unsigned zeros = 0;
	for (size_t i = 0; i < n; i++) {
		if (zeros == 2 && rbsp[i] <= 3) { out[j++] = 3; zeros = 0; }
		out[j++] = rbsp[i];
		zeros = rbsp[i] ? 0 : zeros + 1;
	}
	out[0] = out[1] = out[2] = 0; out[3] = (uint8_t)(j - 4);
	return j;
}

static inline size_t vt_hdr_write_obus(const VtStaticHDR *hdr, uint8_t out[VT_HDR_MAX_PREFIX]) {
	size_t n = 0;
	if (hdr->has_clli) {
		out[n++] = 0x2a; out[n++] = 6; out[n++] = 1;
		memcpy(out + n, hdr->clli, 4); n += 4; out[n++] = 0x80;
	}
	uint8_t av1[24];
	if (hdr->has_mdcv && vt_hdr_convert_mdcv(av1, hdr->mdcv, 1)) {
		out[n++] = 0x2a; out[n++] = 26; out[n++] = 2;
		memcpy(out + n, av1, 24); n += 24; out[n++] = 0x80;
	}
	return n;
}

#endif
