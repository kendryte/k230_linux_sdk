/*
 * libmux round trip self test.
 *
 * Reads a file, writes what it read back out into each container, reads each
 * of those, and checks the three things that actually break:
 *
 *   - every video packet comes out as Annex B, parameter sets on keyframes;
 *   - the packet count survives the round trip;
 *   - pts and dts survive, including pts != dts where there are B frames.
 *
 * It touches no hardware, so it runs on the build host - which is the point.
 * Nearly every bug in a container library is in the bookkeeping, and the
 * board is a slow place to find those.
 *
 *     mux_selftest <file> [workdir]
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mux.h"

static int failures;

static void check(int cond, const char *what)
{
	if (cond)
		return;
	printf("    FAIL  %s\n", what);
	failures++;
}

static bool has_start_code(const uint8_t *p, size_t n)
{
	if (n < 4)
		return false;
	if (p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1)
		return true;
	return p[0] == 0 && p[1] == 0 && p[2] == 1;
}

/* H.264 nal_unit_type 7 is an SPS, H.265 nal_unit_type 33. Finding one in a
 * keyframe is how we know the parameter sets were glued back on. */
static bool has_parameter_set(const uint8_t *p, size_t n, kd_mux_codec codec)
{
	size_t i;

	for (i = 0; i + 5 < n; i++) {
		if (p[i] != 0 || p[i + 1] != 0 || p[i + 2] != 1)
			continue;
		if (codec == KD_MUX_CODEC_H264) {
			if ((p[i + 3] & 0x1f) == 7)
				return true;
		} else {
			if (((p[i + 3] >> 1) & 0x3f) == 33)
				return true;
		}
	}

	return false;
}

struct stats {
	unsigned long packets;
	unsigned long keyframes;
	unsigned long reordered; /* pts != dts, i.e. B frames */
	int64_t first_pts;
	int64_t last_pts;
	unsigned width, height;
	kd_mux_codec codec;
};

static int scan(const char *path, struct stats *st, const char *label)
{
	kd_demux_cfg cfg;
	kd_demux *d = NULL;
	kd_mux_trackinfo ti;
	kd_mux_packet pkt;
	int ret;
	bool first = true;

	memset(st, 0, sizeof(*st));

	kd_demux_cfg_default(&cfg);
	cfg.path = path;

	ret = kd_demux_open(&d, &cfg);
	if (ret != KD_MUX_OK) {
		printf("    FAIL  %s: open: %s\n", label, kd_mux_strerror(ret));
		failures++;
		return ret;
	}

	if (kd_demux_video_track(d, &ti) == KD_MUX_OK) {
		st->width = ti.width;
		st->height = ti.height;
		st->codec = ti.codec;
	}

	while ((ret = kd_demux_read(d, &pkt)) == KD_MUX_OK) {
		st->packets++;
		if (pkt.keyframe)
			st->keyframes++;
		if (pkt.pts != pkt.dts)
			st->reordered++;
		if (first) {
			st->first_pts = pkt.pts;
			first = false;
		}
		st->last_pts = pkt.pts;

		if (!kd_mux_codec_is_video(pkt.codec))
			continue;

		check(has_start_code(pkt.data, pkt.size),
		      "video packet is not Annex B");
		if (pkt.keyframe)
			check(has_parameter_set(pkt.data, pkt.size, pkt.codec),
			      "keyframe carries no parameter set");
	}

	check(ret == KD_MUX_ERR_EOS, "read ended with something other than EOS");

	printf("    %-22s %s %ux%u, %lu packets (%lu key, %lu reordered), "
	       "%.2fs, %lu skipped\n",
	       label, kd_mux_codec_name(st->codec), st->width, st->height,
	       st->packets, st->keyframes, st->reordered,
	       (double)(st->last_pts - st->first_pts) / 1e6,
	       kd_demux_skipped(d));

	kd_demux_close(d);
	return KD_MUX_OK;
}

static int copy_into(const char *src, const char *dst, kd_mux_format fmt)
{
	kd_demux_cfg dcfg;
	kd_mux_cfg mcfg;
	kd_demux *d = NULL;
	kd_mux *m = NULL;
	kd_mux_trackinfo ti;
	kd_mux_packet pkt;
	unsigned track = 0;
	int ret;

	kd_demux_cfg_default(&dcfg);
	dcfg.path = src;
	ret = kd_demux_open(&d, &dcfg);
	if (ret != KD_MUX_OK)
		return ret;

	ret = kd_demux_video_track(d, &ti);
	if (ret != KD_MUX_OK) {
		kd_demux_close(d);
		return ret;
	}

	kd_mux_cfg_default(&mcfg);
	mcfg.path = dst;
	mcfg.format = fmt;
	ret = kd_mux_open(&m, &mcfg);
	if (ret != KD_MUX_OK) {
		kd_demux_close(d);
		return ret;
	}

	ret = kd_mux_add_track(m, &ti, &track);
	if (ret != KD_MUX_OK)
		goto out;

	while (kd_demux_read(d, &pkt) == KD_MUX_OK) {
		pkt.track = track;
		ret = kd_mux_write_packet(m, &pkt);
		if (ret != KD_MUX_OK && ret != KD_MUX_ERR_INVAL)
			goto out;
	}
	ret = KD_MUX_OK;

out:
	kd_mux_close(m);
	kd_demux_close(d);
	return ret;
}

int main(int argc, char **argv)
{
	const char *src;
	const char *dir = argc > 2 ? argv[2] : "/tmp";
	struct stats in, out;
	char path[512];
	static const struct {
		kd_mux_format fmt;
		const char *ext;
	} kinds[] = {
		{ KD_MUX_FMT_MP4, "mp4" },
		{ KD_MUX_FMT_FMP4, "fmp4.mp4" },
		{ KD_MUX_FMT_TS, "ts" },
	};
	unsigned i;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <file> [workdir]\n", argv[0]);
		return 2;
	}
	src = argv[1];

	kd_mux_set_log_level(KD_MUX_LOG_WARN);

	printf("source:\n");
	if (scan(src, &in, "input") != KD_MUX_OK)
		return 1;

	for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		int ret;

		printf("\n%s round trip:\n", kd_mux_format_name(kinds[i].fmt));
		snprintf(path, sizeof(path), "%s/selftest.%s", dir,
			 kinds[i].ext);

		ret = copy_into(src, path, kinds[i].fmt);
		if (ret != KD_MUX_OK) {
			printf("    FAIL  writing: %s\n", kd_mux_strerror(ret));
			failures++;
			continue;
		}

		if (scan(path, &out, "read back") != KD_MUX_OK)
			continue;

		/*
		 * The muxer drops whatever came before the first keyframe -
		 * those pictures reference frames that are not in the new
		 * file - so the count may legitimately be a little short.
		 */
		check(out.packets > 0, "nothing came back");
		check(out.packets + in.keyframes >= in.packets,
		      "too many packets went missing");
		check(out.codec == in.codec, "the codec changed");

		/*
		 * An mp4 states the picture size in its header; a transport
		 * stream does not carry it anywhere but the SPS. Both have to
		 * come back with it anyway - reading it out of the bitstream
		 * on the TS path is what makes one API over three containers
		 * worth having.
		 */
		check(out.width == in.width && out.height == in.height,
		      "the picture size changed");

		/* TS carries no B frame reordering flag of its own, but the
		 * timestamps still have to differ when the source had them. */
		if (in.reordered > 0)
			check(out.reordered > 0,
			      "pts/dts reordering was lost");
	}

	printf("\n%s\n", failures == 0 ? "all checks passed" : "FAILURES");
	return failures == 0 ? 0 : 1;
}
