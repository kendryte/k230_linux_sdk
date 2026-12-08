/*
 * The picture size, read out of the bitstream itself.
 *
 * A transport stream says nothing about how big its pictures are - the only
 * copy of that number is inside the SPS. An mp4 has it in the track header,
 * so this is only reached on the TS path, and only once per track.
 *
 * edge_ai_box_demo carries a copy of this parser as spsinfo.c, for the RTSP
 * path. The duplicate is deliberate: that file is kept byte for byte
 * identical to rtsp_display_demo's so the two demos stay diffable, and a
 * library cannot reach into a demo's sources anyway.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mux_internal.h"

#include <string.h>

#define MUX_SPS_MAX_SPS 512

/*
 * Exp-Golomb will read any number out of any bytes, so a parameter set that
 * was never one still produces a width and a height. Anything outside what a
 * video can actually be is treated as "could not read it" and sends the
 * channel down the slow path, which finds out the honest way.
 */
#define MUX_SPS_MIN_DIM 16
#define MUX_SPS_MAX_DIM 8192

struct bits {
	const uint8_t *p;
	size_t len; /* bytes */
	size_t pos; /* bits consumed */
	int overrun;
};

static unsigned bits_u(struct bits *b, unsigned n)
{
	unsigned v = 0;
	unsigned i;

	for (i = 0; i < n; i++) {
		size_t byte = b->pos >> 3;
		unsigned shift;

		if (byte >= b->len) {
			b->overrun = 1;
			return 0;
		}

		shift = 7 - (unsigned)(b->pos & 7);
		v = (v << 1) | ((b->p[byte] >> shift) & 1);
		b->pos++;
	}

	return v;
}

static void bits_skip(struct bits *b, unsigned n)
{
	b->pos += n;
	if ((b->pos >> 3) > b->len)
		b->overrun = 1;
}

/* Exp-Golomb, unsigned. Capped so that a corrupt stream cannot spin here. */
static unsigned bits_ue(struct bits *b)
{
	unsigned zeros = 0;

	while (!b->overrun && bits_u(b, 1) == 0) {
		if (++zeros > 31) {
			b->overrun = 1;
			return 0;
		}
	}

	if (b->overrun || zeros == 0)
		return 0;

	return (1u << zeros) - 1 + bits_u(b, zeros);
}

static int bits_se(struct bits *b)
{
	unsigned v = bits_ue(b);

	/* 0 -> 0, 1 -> 1, 2 -> -1, 3 -> 2, ... */
	return (v & 1) ? (int)((v + 1) / 2) : -(int)(v / 2);
}

/*
 * Strip the emulation prevention bytes: a 0x03 that was inserted only so that
 * the payload could not contain a start code. Done into a fixed buffer
 * because a parameter set is tens of bytes, never thousands.
 */
static size_t unescape(const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
	size_t i, o = 0;
	unsigned zeros = 0;

	for (i = 0; i < n && o < cap; i++) {
		if (zeros >= 2 && in[i] == 0x03) {
			zeros = 0;
			continue;
		}
		zeros = in[i] == 0 ? zeros + 1 : 0;
		out[o++] = in[i];
	}

	return o;
}

/* ---------------------------------------------------------------- H.264 */

static void skip_scaling_list(struct bits *b, unsigned size)
{
	int last = 8, next = 8;
	unsigned i;

	for (i = 0; i < size && !b->overrun; i++) {
		if (next != 0)
			next = (last + bits_se(b) + 256) % 256;
		last = next == 0 ? last : next;
	}
}

static int parse_h264_sps(const uint8_t *rbsp, size_t len, unsigned *width,
			  unsigned *height)
{
	struct bits b;
	unsigned profile_idc;
	unsigned chroma_format_idc = 1;
	unsigned frame_mbs_only;
	unsigned w_mbs, h_map_units;
	unsigned crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
	unsigned sub_w = 2, sub_h = 2;
	unsigned poc_type;
	unsigned i;

	memset(&b, 0, sizeof(b));
	b.p = rbsp;
	b.len = len;

	profile_idc = bits_u(&b, 8);
	bits_skip(&b, 8); /* constraint flags + reserved */
	bits_skip(&b, 8); /* level_idc */
	bits_ue(&b); /* seq_parameter_set_id */

	switch (profile_idc) {
	case 100:
	case 110:
	case 122:
	case 244:
	case 44:
	case 83:
	case 86:
	case 118:
	case 128:
	case 138:
	case 139:
	case 134:
	case 135:
		chroma_format_idc = bits_ue(&b);
		if (chroma_format_idc == 3)
			bits_skip(&b, 1); /* separate_colour_plane_flag */
		bits_ue(&b); /* bit_depth_luma_minus8 */
		bits_ue(&b); /* bit_depth_chroma_minus8 */
		bits_skip(&b, 1); /* qpprime_y_zero_transform_bypass_flag */
		if (bits_u(&b, 1)) { /* seq_scaling_matrix_present_flag */
			unsigned lists = chroma_format_idc != 3 ? 8 : 12;

			for (i = 0; i < lists && !b.overrun; i++) {
				if (bits_u(&b, 1))
					skip_scaling_list(&b, i < 6 ? 16 : 64);
			}
		}
		break;
	default:
		break;
	}

	bits_ue(&b); /* log2_max_frame_num_minus4 */
	poc_type = bits_ue(&b);
	if (poc_type == 0) {
		bits_ue(&b); /* log2_max_pic_order_cnt_lsb_minus4 */
	} else if (poc_type == 1) {
		unsigned n;

		bits_skip(&b, 1); /* delta_pic_order_always_zero_flag */
		bits_se(&b); /* offset_for_non_ref_pic */
		bits_se(&b); /* offset_for_top_to_bottom_field */
		n = bits_ue(&b);
		for (i = 0; i < n && !b.overrun; i++)
			bits_se(&b);
	}

	bits_ue(&b); /* max_num_ref_frames */
	bits_skip(&b, 1); /* gaps_in_frame_num_value_allowed_flag */

	w_mbs = bits_ue(&b) + 1;
	h_map_units = bits_ue(&b) + 1;
	frame_mbs_only = bits_u(&b, 1);
	if (!frame_mbs_only)
		bits_skip(&b, 1); /* mb_adaptive_frame_field_flag */
	bits_skip(&b, 1); /* direct_8x8_inference_flag */

	if (bits_u(&b, 1)) { /* frame_cropping_flag */
		crop_l = bits_ue(&b);
		crop_r = bits_ue(&b);
		crop_t = bits_ue(&b);
		crop_b = bits_ue(&b);
	}

	if (b.overrun)
		return -1;

	/* Cropping is counted in chroma samples, so how much a unit is worth
	 * depends on the subsampling. 4:4:4 and monochrome are 1 either way. */
	switch (chroma_format_idc) {
	case 0: /* monochrome */
		sub_w = 1;
		sub_h = 1;
		break;
	case 1: /* 4:2:0 */
		sub_w = 2;
		sub_h = 2;
		break;
	case 2: /* 4:2:2 */
		sub_w = 2;
		sub_h = 1;
		break;
	default: /* 4:4:4 */
		sub_w = 1;
		sub_h = 1;
		break;
	}

	{
		unsigned unit_x = sub_w;
		unsigned unit_y = sub_h * (2 - frame_mbs_only);
		unsigned w = w_mbs * 16;
		unsigned h = h_map_units * 16 * (2 - frame_mbs_only);
		unsigned cut_x = unit_x * (crop_l + crop_r);
		unsigned cut_y = unit_y * (crop_t + crop_b);

		if (cut_x >= w || cut_y >= h)
			return -1;

		*width = w - cut_x;
		*height = h - cut_y;
	}

	return 0;
}

/* ---------------------------------------------------------------- H.265 */

static void skip_profile_tier_level(struct bits *b, unsigned max_sub_minus1)
{
	unsigned sub_profile[8] = { 0 };
	unsigned sub_level[8] = { 0 };
	unsigned i;

	/* general_profile_space(2) tier(1) profile_idc(5)
	 * compatibility_flag[32] progressive/interlaced/non_packed/frame_only(4)
	 * reserved(43) inbld(1) level_idc(8) = 96 bits */
	bits_skip(b, 96);

	for (i = 0; i < max_sub_minus1 && i < 8; i++) {
		sub_profile[i] = bits_u(b, 1);
		sub_level[i] = bits_u(b, 1);
	}

	if (max_sub_minus1 > 0)
		bits_skip(b, 2 * (8 - max_sub_minus1));

	for (i = 0; i < max_sub_minus1 && i < 8; i++) {
		if (sub_profile[i])
			bits_skip(b, 88);
		if (sub_level[i])
			bits_skip(b, 8);
	}
}

static int parse_h265_sps(const uint8_t *rbsp, size_t len, unsigned *width,
			  unsigned *height)
{
	struct bits b;
	unsigned max_sub_minus1;
	unsigned chroma_format_idc;
	unsigned w, h;
	unsigned crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
	unsigned sub_w, sub_h;

	memset(&b, 0, sizeof(b));
	b.p = rbsp;
	b.len = len;

	bits_skip(&b, 4); /* sps_video_parameter_set_id */
	max_sub_minus1 = bits_u(&b, 3);
	bits_skip(&b, 1); /* sps_temporal_id_nesting_flag */

	skip_profile_tier_level(&b, max_sub_minus1);

	bits_ue(&b); /* sps_seq_parameter_set_id */
	chroma_format_idc = bits_ue(&b);
	if (chroma_format_idc == 3)
		bits_skip(&b, 1); /* separate_colour_plane_flag */

	w = bits_ue(&b);
	h = bits_ue(&b);

	if (bits_u(&b, 1)) { /* conformance_window_flag */
		crop_l = bits_ue(&b);
		crop_r = bits_ue(&b);
		crop_t = bits_ue(&b);
		crop_b = bits_ue(&b);
	}

	if (b.overrun || w == 0 || h == 0)
		return -1;

	switch (chroma_format_idc) {
	case 1: /* 4:2:0 */
		sub_w = 2;
		sub_h = 2;
		break;
	case 2: /* 4:2:2 */
		sub_w = 2;
		sub_h = 1;
		break;
	default: /* monochrome and 4:4:4 */
		sub_w = 1;
		sub_h = 1;
		break;
	}

	if (sub_w * (crop_l + crop_r) >= w || sub_h * (crop_t + crop_b) >= h)
		return -1;

	*width = w - sub_w * (crop_l + crop_r);
	*height = h - sub_h * (crop_t + crop_b);
	return 0;
}

/* ---------------------------------------------------------------- walking */

/*
 * Offset of the next start code at or after @from, with @payload_start left
 * pointing just past it. Both come back as @size when there is none left.
 */
static size_t next_start_code(const uint8_t *data, size_t size, size_t from,
			      size_t *payload_start)
{
	size_t i;

	for (i = from; i + 3 <= size; i++) {
		if (data[i] != 0 || data[i + 1] != 0)
			continue;
		if (data[i + 2] == 1) {
			*payload_start = i + 3;
			return i;
		}
		if (i + 4 <= size && data[i + 2] == 0 && data[i + 3] == 1) {
			*payload_start = i + 4;
			return i;
		}
	}

	*payload_start = size;
	return size;
}

int mux_sps_parse(const uint8_t *data, size_t size, int h265, unsigned *width,
		  unsigned *height)
{
	size_t sc, payload;

	if (data == NULL || width == NULL || height == NULL)
		return -1;

	sc = next_start_code(data, size, 0, &payload);

	while (sc < size) {
		uint8_t rbsp[MUX_SPS_MAX_SPS];
		size_t next_sc, next_payload, end, rbsp_len, header;
		unsigned type, want;

		/* A NAL runs from its payload to wherever the next one starts */
		next_sc = next_start_code(data, size, payload, &next_payload);
		end = next_sc;

		header = h265 ? 2 : 1;
		want = h265 ? 33 /* SPS_NUT */ : 7 /* SPS */;

		if (end > payload + header) {
			type = h265 ? (data[payload] >> 1) & 0x3f :
				      data[payload] & 0x1f;

			if (type == want) {
				rbsp_len = unescape(data + payload + header,
						    end - payload - header,
						    rbsp, sizeof(rbsp));
				if (rbsp_len > 0) {
					unsigned w = 0, h = 0;
					int ok = h265 ?
						 parse_h265_sps(rbsp, rbsp_len,
								&w, &h) :
						 parse_h264_sps(rbsp, rbsp_len,
								&w, &h);

					if (ok == 0 && w >= MUX_SPS_MIN_DIM &&
					    h >= MUX_SPS_MIN_DIM &&
					    w <= MUX_SPS_MAX_DIM &&
					    h <= MUX_SPS_MAX_DIM) {
						*width = w;
						*height = h;
						return 0;
					}
				}
			}
		}

		sc = next_sc;
		payload = next_payload;
	}

	return -1;
}
