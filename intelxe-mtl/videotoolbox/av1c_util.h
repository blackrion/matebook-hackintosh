// SPDX-License-Identifier: MIT
// Shared ISO-BMFF av1C configuration box builder & AV1 Sequence Header operating-point-0 parser
// for IntelXe VideoToolbox encoder (encoder/intelxevenc.c) and offline unit tests (tests/av1c_parse_test.c).
#ifndef INTELXE_VT_AV1C_UTIL_H
#define INTELXE_VT_AV1C_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline size_t vt_av1_leb128(const uint8_t *p, const uint8_t *end, uint64_t *v) {
	*v = 0;
	for (size_t i = 0; i < 8 && p + i < end; i++) {
		*v |= (uint64_t)(p[i] & 0x7fu) << (7u * i);
		if (!(p[i] & 0x80u)) return i + 1;
	}
	return 0;
}

typedef struct { const uint8_t *p; size_t n, pos; int err; } VtAv1SeqBR;

static inline uint32_t vt_av1_seq_f(VtAv1SeqBR *b, int k) {
	uint32_t v = 0;
	while (k-- > 0) {
		if (b->pos >= b->n * 8u) { b->err = 1; return 0; }
		v = (v << 1) | ((b->p[b->pos >> 3] >> (7u - (b->pos & 7u))) & 1u);
		b->pos++;
	}
	return v;
}

static inline void vt_av1_seq_uvlc(VtAv1SeqBR *b) {
	int lz = 0;
	while (!vt_av1_seq_f(b, 1)) {
		if (b->err || ++lz >= 32) { b->err = 1; return; }
	}
	(void)vt_av1_seq_f(b, lz);
}

// Parses AV1 sequence_header_obu() (AV1 spec 5.5) through operating point 0, returning 0 on success or -1 on error.
static inline int vt_av1_parse_seq_op0(const uint8_t *sh, size_t shn,
                                       int *profile_out, int *level_out, int *tier_out) {
	if (!sh || !shn || !profile_out || !level_out || !tier_out) return -1;
	VtAv1SeqBR b = { sh, shn, 0, 0 };
	const int profile = (int)vt_av1_seq_f(&b, 3);
	(void)vt_av1_seq_f(&b, 1);   // still_picture
	const int reduced = (int)vt_av1_seq_f(&b, 1);
	int level = 0, tier = 0;
	if (reduced) {
		level = (int)vt_av1_seq_f(&b, 5);
	} else {
		const int timing = (int)vt_av1_seq_f(&b, 1);
		int dm = 0, bdl = 0;
		if (timing) {
			(void)vt_av1_seq_f(&b, 32);   // num_units_in_display_tick
			(void)vt_av1_seq_f(&b, 32);   // time_scale
			if (vt_av1_seq_f(&b, 1)) vt_av1_seq_uvlc(&b);   // equal_picture_interval
			dm = (int)vt_av1_seq_f(&b, 1);
			if (dm) {
				bdl = (int)vt_av1_seq_f(&b, 5) + 1;
				(void)vt_av1_seq_f(&b, 32);   // num_units_in_decoding_tick
				(void)vt_av1_seq_f(&b, 5);    // buffer_removal_time_length_minus_1
				(void)vt_av1_seq_f(&b, 5);    // frame_presentation_time_length_minus_1
			}
		}
		const int idd = (int)vt_av1_seq_f(&b, 1);   // initial_display_delay_present_flag
		const int ops = (int)vt_av1_seq_f(&b, 5) + 1;
		for (int i = 0; i < ops; i++) {
			(void)vt_av1_seq_f(&b, 12);   // operating_point_idc
			const int lv = (int)vt_av1_seq_f(&b, 5);
			const int tr = lv > 7 ? (int)vt_av1_seq_f(&b, 1) : 0;
			if (i == 0) { level = lv; tier = tr; }
			if (dm && vt_av1_seq_f(&b, 1)) {
				(void)vt_av1_seq_f(&b, bdl);
				(void)vt_av1_seq_f(&b, bdl);
				(void)vt_av1_seq_f(&b, 1);
			}
			if (idd && vt_av1_seq_f(&b, 1)) (void)vt_av1_seq_f(&b, 4);
		}
	}
	if (b.err) return -1;
	*profile_out = profile;
	*level_out = level;
	*tier_out = tier;
	return 0;
}

// Builds an ISO-BMFF AV1CodecConfigurationRecord ('av1C') from an OBU bitstream containing OBU_SEQUENCE_HEADER.
// Returns the total av1C byte length (>= 5) on success, or 0 if no valid sequence header OBU is found or out_cap is too small.
static inline size_t vt_av1_build_av1c(const uint8_t *hdr, size_t hn, int ten_bit,
                                       uint8_t *out, size_t out_cap) {
	if (!hdr || !hn || !out || out_cap < 5u) return 0;
	const uint8_t *p = hdr, *end = hdr + hn, *seq = NULL, *sh = NULL;
	size_t seqn = 0, shn = 0;
	while (p < end) {
		if (p[0] & 0x80u) return 0;   // obu_forbidden_bit
		const int type = (p[0] >> 3) & 0xf, hasext = (p[0] >> 2) & 1, hassize = (p[0] >> 1) & 1;
		const size_t h = 1u + (size_t)hasext;
		if (h > (size_t)(end - p)) return 0;
		uint64_t sz = 0;
		size_t l = 0;
		if (hassize) {
			l = vt_av1_leb128(p + h, end, &sz);
			if (!l) return 0;
		} else {
			sz = (uint64_t)(end - p - h);
		}
		if (sz > (uint64_t)(end - p - h - l)) return 0;
		if (type == 1) {
			seq = p;
			seqn = h + l + (size_t)sz;
			sh = p + h + l;
			shn = (size_t)sz;
			break;
		}
		p += h + l + (size_t)sz;
	}
	int profile = 0, level = 0, tier = 0;
	if (!seq || vt_av1_parse_seq_op0(sh, shn, &profile, &level, &tier) < 0) return 0;
	if (seqn > out_cap - 4u) return 0;
	out[0] = 0x81u;
	out[1] = (uint8_t)(((profile & 7) << 5) | (level & 0x1f));
	out[2] = (uint8_t)(((tier & 1) << 7) | ((ten_bit ? 1 : 0) << 6) | (0 << 5) | (0 << 4) | (1 << 3) | (1 << 2) | 0);
	out[3] = 0u;
	// All configOBUs must carry sizes. Without this the sequence header
	// consumes the static HDR metadata OBUs that follow it in av1C.
	if (!(seq[0] & 2)) {
		size_t h = seqn - shn, len = shn;
		uint8_t leb[8]; size_t k = 0;
		do {
			if (k == sizeof leb) return 0;
			leb[k++] = (uint8_t)((len & 0x7f) | (len >= 128 ? 0x80 : 0));
			len >>= 7;
		} while (len);
		if (k > out_cap - 4u - seqn) return 0;
		memcpy(out + 4, seq, h); out[4] |= 2;
		memcpy(out + 4 + h, leb, k);
		memcpy(out + 4 + h + k, sh, shn);
		return 4u + seqn + k;
	}
	memcpy(out + 4, seq, seqn);
	return 4u + seqn;
}

#endif // INTELXE_VT_AV1C_UTIL_H
