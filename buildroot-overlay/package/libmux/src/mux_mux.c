/*
 * The muxer: MP4 and fMP4 through libmov, TS through libmpeg. See mux.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mux_internal.h"

#include <stdlib.h>
#include <string.h>

#include <fmp4-writer.h>
#include <mov-format.h>
#include <mov-writer.h>
#include <mpeg-ts.h>
#include <mpeg4-avc.h>
#include <mpeg4-hevc.h>

#define MUX_MAX_TRACKS 8
#define MUX_CONV_SIZE (2u << 20)
#define MUX_EXTRA_SIZE 1024

struct otrack {
	bool used;
	kd_mux_track_type type;
	kd_mux_codec codec;

	unsigned width, height;
	unsigned channels, sample_rate, bits;

	int id; /* track/stream number underneath, -1 until created */

	/* Video only: filled from the first keyframe. */
	bool have_cfg;
	struct mpeg4_avc_t avc;
	struct mpeg4_hevc_t hevc;

	bool have_dts;
	int64_t last_dts;
};

struct kd_mux {
	FILE *fp;
	kd_mux_format fmt;
	bool faststart;

	mov_writer_t *mov;
	fmp4_writer_t *fmp4;
	void *ts;

	struct otrack tracks[MUX_MAX_TRACKS];
	unsigned ntracks;

	/* True once the underlying tracks exist and packets may flow. */
	bool started;

	uint8_t *conv;
	size_t convcap;

	unsigned long packets;
	uint64_t bytes;
	int io_error;
};

/* ---------------------------------------------------------------------- */
/* file IO, shared by both libraries                                      */

static int w_read(void *param, void *data, uint64_t bytes)
{
	return fread(data, 1, (size_t)bytes, (FILE *)param) == bytes ? 0 : -1;
}

static int w_write(void *param, const void *data, uint64_t bytes)
{
	return fwrite(data, 1, (size_t)bytes, (FILE *)param) == bytes ? 0 : -1;
}

static int w_seek(void *param, int64_t offset)
{
	return fseek((FILE *)param, (long)offset,
		     offset >= 0 ? SEEK_SET : SEEK_END);
}

static int64_t w_tell(void *param)
{
	return ftell((FILE *)param);
}

static const struct mov_buffer_t kMovIO = {
	w_read,
	w_write,
	w_seek,
	w_tell,
};

static void *ts_alloc(void *param, size_t bytes)
{
	(void)param;
	return malloc(bytes);
}

static void ts_free(void *param, void *packet)
{
	(void)param;
	free(packet);
}

static int ts_write_cb(void *param, const void *packet, size_t bytes)
{
	struct kd_mux *m = param;

	if (fwrite(packet, 1, bytes, m->fp) != bytes) {
		m->io_error = 1;
		return -1;
	}

	m->bytes += bytes;
	return 0;
}

static const struct mpeg_ts_func_t kTsIO = {
	ts_alloc,
	ts_free,
	ts_write_cb,
};

/* ---------------------------------------------------------------------- */

/*
 * Create the tracks in the file.
 *
 * This cannot happen in kd_mux_add_track(): an mp4 video track is declared
 * with its avcC/hvcC, and those are inside the first keyframe, which has not
 * arrived yet. Both libraries also insist that every track exists before the
 * first packet is written, so the tracks cannot be created one at a time as
 * their first keyframes turn up either.
 *
 * So it happens once, here, driven by the first video packet - by which time
 * the parameter sets are in hand and nothing has been written yet.
 */
static int start_tracks(struct kd_mux *m)
{
	unsigned i;

	for (i = 0; i < m->ntracks; i++) {
		struct otrack *t = &m->tracks[i];
		uint8_t extra[MUX_EXTRA_SIZE];
		int nextra = 0;

		if (!t->used)
			continue;

		if (m->fmt == KD_MUX_FMT_TS) {
			/* TS needs no decoder configuration: the parameter
			 * sets travel in the stream itself. */
			t->id = mpeg_ts_add_stream(m->ts,
						   mux_codec_to_psi(t->codec),
						   NULL, 0);
			if (t->id <= 0) {
				MUX_LOGE("the transport stream would not take "
					 "a %s track",
					 kd_mux_codec_name(t->codec));
				return KD_MUX_ERR_CODEC;
			}
			continue;
		}

		if (t->type == KD_MUX_TRACK_VIDEO) {
			if (!t->have_cfg) {
				MUX_LOGE("video track has no parameter sets "
					 "yet");
				return KD_MUX_ERR_STATE;
			}

			if (t->codec == KD_MUX_CODEC_H264)
				nextra = mpeg4_avc_decoder_configuration_record_save(
					&t->avc, extra, sizeof(extra));
			else
				nextra = mpeg4_hevc_decoder_configuration_record_save(
					&t->hevc, extra, sizeof(extra));

			if (nextra <= 0) {
				MUX_LOGE("building the decoder configuration "
					 "record failed");
				return KD_MUX_ERR_FORMAT;
			}

			t->id = m->fmp4 != NULL ?
					fmp4_writer_add_video(
						m->fmp4,
						mux_codec_to_mov(t->codec),
						(int)t->width, (int)t->height,
						extra, (size_t)nextra) :
					mov_writer_add_video(
						m->mov,
						mux_codec_to_mov(t->codec),
						(int)t->width, (int)t->height,
						extra, (size_t)nextra);
		} else {
			t->id = m->fmp4 != NULL ?
					fmp4_writer_add_audio(
						m->fmp4,
						mux_codec_to_mov(t->codec),
						(int)t->channels, (int)t->bits,
						(int)t->sample_rate, NULL, 0) :
					mov_writer_add_audio(
						m->mov,
						mux_codec_to_mov(t->codec),
						(int)t->channels, (int)t->bits,
						(int)t->sample_rate, NULL, 0);
		}

		if (t->id < 0) {
			MUX_LOGE("the file would not take a %s track",
				 kd_mux_codec_name(t->codec));
			return KD_MUX_ERR_CODEC;
		}
	}

	m->started = true;
	return KD_MUX_OK;
}

/*
 * Annex B in, length prefixes out, and the parameter sets lifted into @t on
 * the way past.
 *
 * The parameter sets are also dropped from the picture data here, which is
 * what an mp4 requires - it keeps exactly one copy, in the track header, and
 * a stream that repeats them before every keyframe (as RTSP and the K230
 * encoder both do) would otherwise carry them twice.
 */
static int video_to_mp4(struct kd_mux *m, struct otrack *t, const void *data,
			size_t bytes, size_t *outsize)
{
	int vcl = 0, update = 0;
	int n;

	if (t->codec == KD_MUX_CODEC_H264)
		n = h264_annexbtomp4(&t->avc, data, bytes, m->conv, m->convcap,
				     &vcl, &update);
	else
		n = h265_annexbtomp4(&t->hevc, data, bytes, m->conv, m->convcap,
				     &vcl, &update);

	if (n <= 0) {
		MUX_LOGW("converting a %zu byte packet from Annex B failed (%d)",
			 bytes, n);
		return KD_MUX_ERR_FORMAT;
	}

	/* The conversion fills in the parameter sets as it finds them; a
	 * stream whose first packet has none cannot start a track. */
	if (t->codec == KD_MUX_CODEC_H264)
		t->have_cfg = t->avc.nb_sps > 0 && t->avc.nb_pps > 0;
	else
		t->have_cfg = t->hevc.numOfArrays > 0;

	*outsize = (size_t)n;
	return KD_MUX_OK;
}

/* ---------------------------------------------------------------------- */

void kd_mux_cfg_default(kd_mux_cfg *cfg)
{
	if (cfg == NULL)
		return;

	memset(cfg, 0, sizeof(*cfg));
	cfg->format = KD_MUX_FMT_AUTO;
}

int kd_mux_open(kd_mux **out, const kd_mux_cfg *cfg)
{
	struct kd_mux *m;
	int ret;

	if (out == NULL || cfg == NULL || cfg->path == NULL)
		return KD_MUX_ERR_INVAL;

	*out = NULL;

	m = calloc(1, sizeof(*m));
	if (m == NULL)
		return KD_MUX_ERR_NOMEM;

	m->fmt = cfg->format != KD_MUX_FMT_AUTO ?
			 cfg->format :
			 mux_format_from_path(cfg->path);
	m->faststart = cfg->faststart;

	m->convcap = MUX_CONV_SIZE;
	m->conv = malloc(m->convcap);
	if (m->conv == NULL) {
		ret = KD_MUX_ERR_NOMEM;
		goto fail;
	}

	m->fp = fopen(cfg->path, "wb+");
	if (m->fp == NULL) {
		MUX_LOGE("cannot create %s", cfg->path);
		ret = KD_MUX_ERR_IO;
		goto fail;
	}

	switch (m->fmt) {
	case KD_MUX_FMT_TS:
		m->ts = mpeg_ts_create(&kTsIO, m);
		if (m->ts == NULL) {
			ret = KD_MUX_ERR_NOMEM;
			goto fail;
		}
		break;

	case KD_MUX_FMT_FMP4:
		m->fmp4 = fmp4_writer_create(&kMovIO, m->fp, 0);
		if (m->fmp4 == NULL) {
			ret = KD_MUX_ERR_NOMEM;
			goto fail;
		}
		break;

	default:
		m->mov = mov_writer_create(&kMovIO, m->fp,
					   m->faststart ? MOV_FLAG_FASTSTART : 0);
		if (m->mov == NULL) {
			ret = KD_MUX_ERR_NOMEM;
			goto fail;
		}
		break;
	}

	for (unsigned i = 0; i < MUX_MAX_TRACKS; i++)
		m->tracks[i].id = -1;

	*out = m;
	return KD_MUX_OK;

fail:
	if (m->fp != NULL)
		fclose(m->fp);
	free(m->conv);
	free(m);
	return ret;
}

int kd_mux_add_track(kd_mux *m, const kd_mux_trackinfo *info, unsigned *track)
{
	struct otrack *t;

	if (m == NULL || info == NULL || track == NULL)
		return KD_MUX_ERR_INVAL;
	if (m->started)
		return KD_MUX_ERR_STATE;
	if (m->ntracks >= MUX_MAX_TRACKS)
		return KD_MUX_ERR_INVAL;
	if (mux_codec_to_mov(info->codec) == 0)
		return KD_MUX_ERR_CODEC;
	if (info->type == KD_MUX_TRACK_VIDEO &&
	    (info->width == 0 || info->height == 0)) {
		MUX_LOGE("a video track needs its size up front");
		return KD_MUX_ERR_INVAL;
	}

	t = &m->tracks[m->ntracks];
	memset(t, 0, sizeof(*t));
	t->used = true;
	t->id = -1;
	t->type = info->type;
	t->codec = info->codec;
	t->width = info->width;
	t->height = info->height;
	t->channels = info->channels;
	t->sample_rate = info->sample_rate;
	t->bits = info->bits_per_sample;

	*track = m->ntracks++;
	return KD_MUX_OK;
}

int kd_mux_write_packet(kd_mux *m, const kd_mux_packet *pkt)
{
	struct otrack *t;
	const void *data;
	size_t size;
	int64_t pts, dts;
	int flags = 0;
	int ret;

	if (m == NULL || pkt == NULL || pkt->data == NULL || pkt->size == 0)
		return KD_MUX_ERR_INVAL;
	if (pkt->track >= m->ntracks)
		return KD_MUX_ERR_INVAL;
	if (m->io_error)
		return KD_MUX_ERR_IO;

	t = &m->tracks[pkt->track];
	data = pkt->data;
	size = pkt->size;
	pts = pkt->pts;
	/* Both are taken as given. Treating a zero dts as "not filled in" and
	 * substituting the pts would be wrong for the very first packet of
	 * every file, where zero is exactly the right answer. */
	dts = pkt->dts;

	/*
	 * An index built from timestamps that go backwards is unplayable, and
	 * the usual cause - a wall clock being stepped - gives no other sign.
	 * Refusing the packet loses one frame; writing it loses the file.
	 */
	if (t->have_dts && dts < t->last_dts) {
		MUX_LOGW("track %u: dts went backwards, %lldus after %lldus",
			 pkt->track, (long long)dts, (long long)t->last_dts);
		return KD_MUX_ERR_INVAL;
	}

	if (pkt->keyframe)
		flags |= MOV_AV_FLAG_KEYFREAME;

	/* MP4 wants length prefixes; TS takes the Annex B as it is. */
	if (m->fmt != KD_MUX_FMT_TS && t->type == KD_MUX_TRACK_VIDEO) {
		size_t n;

		ret = video_to_mp4(m, t, pkt->data, pkt->size, &n);
		if (ret != KD_MUX_OK)
			return ret;
		data = m->conv;
		size = n;
	}

	if (!m->started) {
		/*
		 * An mp4 video track is declared with its avcC/hvcC, so it
		 * cannot exist until a keyframe has gone past and left the
		 * parameter sets behind. Packets before that are dropped on
		 * purpose: they reference pictures that will not be in the
		 * file.
		 *
		 * TS declares nothing - the parameter sets travel in the
		 * stream - so waiting for them there would mean waiting
		 * forever and writing an empty file.
		 */
		if (m->fmt != KD_MUX_FMT_TS &&
		    t->type == KD_MUX_TRACK_VIDEO && !t->have_cfg)
			return KD_MUX_OK;

		ret = start_tracks(m);
		if (ret != KD_MUX_OK)
			return ret;
	}

	if (t->id < 0)
		return KD_MUX_ERR_STATE;

	if (m->fmt == KD_MUX_FMT_TS) {
		ret = mpeg_ts_write(m->ts, t->id, flags, MUX_US_TO_90K(pts),
				    MUX_US_TO_90K(dts), data, size);
	} else if (m->fmp4 != NULL) {
		ret = fmp4_writer_write(m->fmp4, t->id, data, size,
					MUX_US_TO_MS(pts), MUX_US_TO_MS(dts),
					flags);
		m->bytes = (uint64_t)ftell(m->fp);
	} else {
		ret = mov_writer_write(m->mov, t->id, data, size,
				       MUX_US_TO_MS(pts), MUX_US_TO_MS(dts),
				       flags);
		m->bytes = (uint64_t)ftell(m->fp);
	}

	if (ret != 0 || m->io_error) {
		MUX_LOGE("writing a %zu byte packet failed (%d)", size, ret);
		return KD_MUX_ERR_IO;
	}

	t->have_dts = true;
	t->last_dts = dts;
	m->packets++;
	return KD_MUX_OK;
}

unsigned long kd_mux_packets(const kd_mux *m)
{
	return m != NULL ? m->packets : 0;
}

uint64_t kd_mux_bytes(const kd_mux *m)
{
	return m != NULL ? m->bytes : 0;
}

int kd_mux_close(kd_mux *m)
{
	int ret = KD_MUX_OK;

	if (m == NULL)
		return KD_MUX_ERR_INVAL;

	/* Destroying the writer is what writes the index, so a file that
	 * never got a track is also a file that never got a header. */
	if (m->mov != NULL)
		mov_writer_destroy(m->mov);
	if (m->fmp4 != NULL)
		fmp4_writer_destroy(m->fmp4);
	if (m->ts != NULL)
		mpeg_ts_destroy(m->ts);

	if (m->fp != NULL) {
		if (fflush(m->fp) != 0)
			ret = KD_MUX_ERR_IO;
		m->bytes = (uint64_t)ftell(m->fp);
		if (fclose(m->fp) != 0)
			ret = KD_MUX_ERR_IO;
	}

	if (m->io_error)
		ret = KD_MUX_ERR_IO;

	free(m->conv);
	free(m);
	return ret;
}
