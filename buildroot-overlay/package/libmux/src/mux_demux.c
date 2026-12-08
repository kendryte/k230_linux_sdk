/*
 * The demuxer: MP4 / fMP4 through libmov, TS through libmpeg, both turned
 * into one pull-shaped stream of Annex B packets. See mux.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mux_internal.h"

#include <stdlib.h>
#include <string.h>

#include <mov-reader.h>
#include <mov-format.h>
#include <mpeg-ts.h>
#include <mpeg4-avc.h>
#include <mpeg4-hevc.h>

#define MUX_MAX_TRACKS 8
#define MUX_DEFAULT_PACKET (1u << 20)

/* Room for the parameter sets the conversion glues in front of a keyframe,
 * on top of the packet itself. A few hundred bytes in practice. */
#define MUX_ANNEXB_HEADROOM (64u << 10)

/*
 * A transport stream packet, and how many to read from the file at a time.
 *
 * The size matters more than it looks: ts_demuxer_input() takes exactly one
 * 188 byte packet per call. It says so with an assert(), which a release
 * build turns off - hand it a whole buffer and it quietly treats the first
 * packet's header as describing all of it, losing most of the stream without
 * reporting anything. So the file is read in blocks and fed a packet at a
 * time.
 */
#define MUX_TS_PACKET 188
#define MUX_TS_CHUNK (MUX_TS_PACKET * 64)

struct track_priv {
	bool present;
	bool want; /* false = dropped by video_only */
	kd_mux_codec codec;
	bool have_cfg;
	struct mpeg4_avc_t avc;
	struct mpeg4_hevc_t hevc;
};

/* TS arrives through a callback and leaves through a return value, so what a
 * single input chunk produces has to be parked somewhere in between. */
struct pktnode {
	struct pktnode *next;
	unsigned track;
	kd_mux_codec codec;
	int64_t pts, dts;
	bool keyframe;
	size_t size;
	uint8_t data[];
};

struct kd_demux {
	FILE *fp;
	kd_mux_format fmt;
	bool video_only;
	size_t max_packet;

	kd_mux_trackinfo tracks[MUX_MAX_TRACKS];
	struct track_priv priv[MUX_MAX_TRACKS];
	unsigned ntracks;

	/* MP4 */
	mov_reader_t *mov;
	void *readbuf;
	size_t readcap;

	/* The Annex B a caller sees. One buffer, overwritten every read -
	 * which is exactly what the documented lifetime says. */
	uint8_t *out;
	size_t outcap;

	/* TS */
	struct ts_demuxer_t *ts;
	uint8_t *tschunk;
	/* Bytes of a packet left over when a read did not land on a packet
	 * boundary - the tail of a file, mostly. */
	uint8_t tspart[MUX_TS_PACKET];
	size_t tspartn;
	struct pktnode *qhead, *qtail;
	bool ts_eof;

	/* Filled in by the libmov callback, read by kd_demux_read(). */
	bool got;
	kd_mux_packet pkt;

	int64_t duration_us;
	unsigned long packets;
	unsigned long skipped;
};

/* ---------------------------------------------------------------------- */

static int find_track(struct kd_demux *d, unsigned track)
{
	unsigned i;

	for (i = 0; i < d->ntracks; i++) {
		if (d->tracks[i].track == track)
			return (int)i;
	}

	return -1;
}

/*
 * Turn one length-prefixed video packet into Annex B.
 *
 * The conversion also puts the parameter sets in front of every keyframe,
 * which is what librtsp_client does and therefore what the rest of the
 * pipeline already expects. Without them a decoder started mid-file has
 * nothing describing the picture and fails on the first frame.
 */
static int to_annexb(struct kd_demux *d, struct track_priv *p,
		     const void *data, size_t bytes, const uint8_t **out,
		     size_t *outsize)
{
	int n;

	if (!p->have_cfg) {
		MUX_LOGW("track has no decoder configuration, packet dropped");
		return KD_MUX_ERR_FORMAT;
	}

	if (p->codec == KD_MUX_CODEC_H264)
		n = h264_mp4toannexb(&p->avc, data, bytes, d->out, d->outcap);
	else
		n = h265_mp4toannexb(&p->hevc, data, bytes, d->out, d->outcap);

	if (n <= 0) {
		MUX_LOGW("converting a %zu byte packet to Annex B failed (%d)",
			 bytes, n);
		return KD_MUX_ERR_FORMAT;
	}

	*out = d->out;
	*outsize = (size_t)n;
	return KD_MUX_OK;
}

/* ---------------------------------------------------------------------- */
/* MP4 / fMP4                                                             */

static int mov_read(void *param, void *data, uint64_t bytes)
{
	return fread(data, 1, (size_t)bytes, (FILE *)param) == bytes ? 0 : -1;
}

static int mov_write(void *param, const void *data, uint64_t bytes)
{
	(void)param;
	(void)data;
	(void)bytes;
	return -1; /* read only */
}

static int mov_seek(void *param, int64_t offset)
{
	return fseek((FILE *)param, (long)offset,
		     offset >= 0 ? SEEK_SET : SEEK_END);
}

static int64_t mov_tell(void *param)
{
	return ftell((FILE *)param);
}

static const struct mov_buffer_t kMovIO = {
	mov_read,
	mov_write,
	mov_seek,
	mov_tell,
};

static void on_video_track(void *param, uint32_t track, uint8_t object,
			   int width, int height, const void *extra,
			   size_t bytes)
{
	struct kd_demux *d = param;
	kd_mux_trackinfo *ti;
	struct track_priv *p;

	if (d->ntracks >= MUX_MAX_TRACKS)
		return;

	ti = &d->tracks[d->ntracks];
	p = &d->priv[d->ntracks];

	memset(ti, 0, sizeof(*ti));
	memset(p, 0, sizeof(*p));

	ti->type = KD_MUX_TRACK_VIDEO;
	ti->codec = mux_codec_from_mov(object);
	ti->track = track;
	ti->width = (unsigned)(width > 0 ? width : 0);
	ti->height = (unsigned)(height > 0 ? height : 0);

	p->present = true;
	p->want = true;
	p->codec = ti->codec;

	/*
	 * The parameter sets live in the track header as avcC or hvcC, not in
	 * the picture data. Loading them here is what lets every keyframe get
	 * them glued back on later.
	 */
	if (extra != NULL && bytes > 0) {
		if (ti->codec == KD_MUX_CODEC_H264) {
			if (mpeg4_avc_decoder_configuration_record_load(
				    extra, bytes, &p->avc) > 0) {
				/*
				 * libmov hands every sample over with a four
				 * byte length whatever the file said, so the
				 * conversion has to be told four - not what
				 * avcC carries, which may be 1, 2 or 4.
				 */
				p->avc.nalu = 4;
				p->have_cfg = true;
			}
		} else if (ti->codec == KD_MUX_CODEC_H265) {
			if (mpeg4_hevc_decoder_configuration_record_load(
				    extra, bytes, &p->hevc) > 0) {
				p->hevc.lengthSizeMinusOne = 3;
				p->have_cfg = true;
			}
		}
	}

	if (!p->have_cfg)
		MUX_LOGW("video track %u carries no usable avcC/hvcC", track);

	d->ntracks++;
}

static void on_audio_track(void *param, uint32_t track, uint8_t object,
			   int channel_count, int bit_per_sample,
			   int sample_rate, const void *extra, size_t bytes)
{
	struct kd_demux *d = param;
	kd_mux_trackinfo *ti;
	struct track_priv *p;

	(void)extra;
	(void)bytes;

	if (d->ntracks >= MUX_MAX_TRACKS)
		return;

	ti = &d->tracks[d->ntracks];
	p = &d->priv[d->ntracks];

	memset(ti, 0, sizeof(*ti));
	memset(p, 0, sizeof(*p));

	ti->type = KD_MUX_TRACK_AUDIO;
	ti->codec = mux_codec_from_mov(object);
	ti->track = track;
	ti->channels = (unsigned)(channel_count > 0 ? channel_count : 0);
	ti->bits_per_sample = (unsigned)(bit_per_sample > 0 ? bit_per_sample : 0);
	ti->sample_rate = (unsigned)(sample_rate > 0 ? sample_rate : 0);

	p->present = true;
	p->want = !d->video_only;
	p->codec = ti->codec;

	d->ntracks++;
}

static void on_subtitle_track(void *param, uint32_t track, uint8_t object,
			      const void *extra, size_t bytes)
{
	(void)param;
	(void)object;
	(void)extra;
	(void)bytes;
	MUX_LOGI("subtitle track %u ignored", track);
}

/*
 * Called from inside mov_reader_read() with one complete sample.
 *
 * Returning without setting d->got is how a sample is dropped - the caller
 * loops and asks for the next one.
 */
static void on_mov_packet(void *param, uint32_t track, const void *buffer,
			  size_t bytes, int64_t pts, int64_t dts, int flags)
{
	struct kd_demux *d = param;
	struct track_priv *p;
	int idx = find_track(d, track);

	if (idx < 0)
		return;

	p = &d->priv[idx];
	if (!p->want)
		return;

	memset(&d->pkt, 0, sizeof(d->pkt));
	d->pkt.track = track;
	d->pkt.codec = p->codec;
	d->pkt.pts = MUX_MS_TO_US(pts);
	d->pkt.dts = MUX_MS_TO_US(dts);
	d->pkt.keyframe = (flags & MOV_AV_FLAG_KEYFREAME) != 0;

	if (mux_codec_is_video(p->codec)) {
		const uint8_t *out;
		size_t outsize;

		if (to_annexb(d, p, buffer, bytes, &out, &outsize) != KD_MUX_OK) {
			d->skipped++;
			return;
		}
		d->pkt.data = out;
		d->pkt.size = outsize;
	} else {
		/* Audio is whatever the codec defines; nothing to convert. */
		if (bytes > d->outcap) {
			d->skipped++;
			return;
		}
		memcpy(d->out, buffer, bytes);
		d->pkt.data = d->out;
		d->pkt.size = bytes;
	}

	d->got = true;
}

static int open_mp4(struct kd_demux *d)
{
	struct mov_reader_trackinfo_t cb = {
		on_video_track,
		on_audio_track,
		on_subtitle_track,
	};

	d->mov = mov_reader_create(&kMovIO, d->fp);
	if (d->mov == NULL) {
		MUX_LOGE("the file is not an mp4 this can read");
		return KD_MUX_ERR_FORMAT;
	}

	if (mov_reader_getinfo(d->mov, &cb, d) != 0) {
		MUX_LOGE("the mp4 header could not be read");
		return KD_MUX_ERR_FORMAT;
	}

	d->duration_us = MUX_MS_TO_US(mov_reader_getduration(d->mov));
	return KD_MUX_OK;
}

static int read_mp4(struct kd_demux *d, kd_mux_packet *pkt)
{
	for (;;) {
		int ret;

		d->got = false;
		ret = mov_reader_read(d->mov, d->readbuf, d->readcap,
				      on_mov_packet, d);
		if (ret == 0)
			return KD_MUX_ERR_EOS;
		if (ret < 0) {
			MUX_LOGE("reading the mp4 failed (%d)", ret);
			return KD_MUX_ERR_IO;
		}

		if (d->got) {
			*pkt = d->pkt;
			d->packets++;
			return KD_MUX_OK;
		}
		/* A dropped audio track, or a packet that would not convert.
		 * Ask for the next one. */
	}
}

/* ---------------------------------------------------------------------- */
/* TS                                                                     */

static int on_ts_packet(void *param, int program, int stream, int codecid,
			int flags, int64_t pts, int64_t dts, const void *data,
			size_t bytes)
{
	struct kd_demux *d = param;
	kd_mux_codec codec = mux_codec_from_psi(codecid);
	struct pktnode *n;
	int idx;

	(void)program;

	if (codec == KD_MUX_CODEC_UNKNOWN || data == NULL || bytes == 0)
		return 0;
	if (d->video_only && !mux_codec_is_video(codec))
		return 0;

	/*
	 * TS has no header listing its tracks: a stream exists from the
	 * moment a packet of it turns up. So the track table is built here,
	 * on the way past, rather than at open.
	 *
	 * Width and height stay zero - a transport stream does not carry
	 * them, they are only in the SPS. Callers that need the size before
	 * the first frame read it from the bitstream themselves.
	 */
	idx = find_track(d, (unsigned)stream);
	if (idx < 0) {
		if (d->ntracks >= MUX_MAX_TRACKS)
			return 0;
		idx = (int)d->ntracks++;
		memset(&d->tracks[idx], 0, sizeof(d->tracks[idx]));
		memset(&d->priv[idx], 0, sizeof(d->priv[idx]));
		d->tracks[idx].type = mux_codec_is_video(codec) ?
					      KD_MUX_TRACK_VIDEO :
					      KD_MUX_TRACK_AUDIO;
		d->tracks[idx].codec = codec;
		d->tracks[idx].track = (unsigned)stream;
		d->priv[idx].present = true;
		d->priv[idx].want = true;
		d->priv[idx].codec = codec;
	}

	/*
	 * Fill the size in from the first keyframe that goes past. It is the
	 * only place a transport stream carries it, and having it means a
	 * caller can size a decoder from kd_demux_video_track() whatever the
	 * container was - which is the whole point of one API over three.
	 */
	if (d->tracks[idx].width == 0 && mux_codec_is_video(codec) &&
	    (flags & MOV_AV_FLAG_KEYFREAME) != 0) {
		unsigned w = 0, h = 0;

		if (mux_sps_parse(data, bytes, codec == KD_MUX_CODEC_H265, &w,
				  &h) == 0) {
			d->tracks[idx].width = w;
			d->tracks[idx].height = h;
		}
	}

	n = malloc(sizeof(*n) + bytes);
	if (n == NULL) {
		d->skipped++;
		return 0;
	}

	n->next = NULL;
	n->track = (unsigned)stream;
	n->codec = codec;
	n->pts = MUX_90K_TO_US(pts);
	n->dts = MUX_90K_TO_US(dts);
	n->keyframe = (flags & MOV_AV_FLAG_KEYFREAME) != 0;
	n->size = bytes;
	/* Already Annex B - a transport stream carries start codes. This is
	 * the whole reason the TS path has no conversion step. */
	memcpy(n->data, data, bytes);

	if (d->qtail != NULL)
		d->qtail->next = n;
	else
		d->qhead = n;
	d->qtail = n;

	return 0;
}

/*
 * Hand @n bytes to the demuxer one 188 byte packet at a time.
 *
 * Whatever does not make up a whole packet is kept for the next call, so a
 * read that stops mid-packet costs nothing. A packet that does not start with
 * the sync byte means the stream is misaligned, and the only way back is to
 * hunt for the next 0x47 - a file written by this library is always aligned,
 * one captured off a wire may not be.
 */
static void ts_feed(struct kd_demux *d, const uint8_t *data, size_t n)
{
	size_t off = 0;

	while (off < n) {
		size_t want = MUX_TS_PACKET - d->tspartn;
		size_t take = n - off < want ? n - off : want;

		memcpy(d->tspart + d->tspartn, data + off, take);
		d->tspartn += take;
		off += take;

		if (d->tspartn < MUX_TS_PACKET)
			return;

		if (d->tspart[0] == 0x47) {
			ts_demuxer_input(d->ts, d->tspart, MUX_TS_PACKET);
			d->tspartn = 0;
			continue;
		}

		/* Resynchronise: drop the leading byte and shift up, so the
		 * next 0x47 in what we already hold becomes the start. */
		memmove(d->tspart, d->tspart + 1, MUX_TS_PACKET - 1);
		d->tspartn = MUX_TS_PACKET - 1;
	}
}

static void ts_queue_clear(struct kd_demux *d)
{
	while (d->qhead != NULL) {
		struct pktnode *n = d->qhead;

		d->qhead = n->next;
		free(n);
	}
	d->qtail = NULL;
}

static int open_ts(struct kd_demux *d)
{
	d->ts = ts_demuxer_create(on_ts_packet, d);
	if (d->ts == NULL)
		return KD_MUX_ERR_NOMEM;

	d->tschunk = malloc(MUX_TS_CHUNK);
	if (d->tschunk == NULL)
		return KD_MUX_ERR_NOMEM;

	/*
	 * A transport stream says nothing about itself until packets of it go
	 * past, so the tracks are discovered by reading a little of it here.
	 * Whatever that produces is kept queued and handed out by the first
	 * kd_demux_read() - nothing is thrown away.
	 */
	{
		unsigned tries;

		for (tries = 0; tries < 64 && d->qhead == NULL; tries++) {
			size_t n = fread(d->tschunk, 1, MUX_TS_CHUNK, d->fp);

			if (n == 0) {
				d->ts_eof = true;
				break;
			}
			ts_feed(d, d->tschunk, n);
		}
	}

	if (d->ntracks == 0) {
		MUX_LOGE("no stream found in the first part of the transport "
			 "stream");
		return KD_MUX_ERR_FORMAT;
	}

	/* No index, so no duration. Saying 0 is honest; guessing from the
	 * bitrate would be a number that looks authoritative and is not. */
	d->duration_us = 0;
	return KD_MUX_OK;
}

static int read_ts(struct kd_demux *d, kd_mux_packet *pkt)
{
	for (;;) {
		struct pktnode *n = d->qhead;

		if (n != NULL) {
			if (n->size > d->outcap) {
				d->qhead = n->next;
				if (d->qhead == NULL)
					d->qtail = NULL;
				free(n);
				d->skipped++;
				continue;
			}

			memcpy(d->out, n->data, n->size);
			memset(pkt, 0, sizeof(*pkt));
			pkt->track = n->track;
			pkt->codec = n->codec;
			pkt->data = d->out;
			pkt->size = n->size;
			pkt->pts = n->pts;
			pkt->dts = n->dts;
			pkt->keyframe = n->keyframe;

			d->qhead = n->next;
			if (d->qhead == NULL)
				d->qtail = NULL;
			free(n);

			d->packets++;
			return KD_MUX_OK;
		}

		if (d->ts_eof)
			return KD_MUX_ERR_EOS;

		{
			size_t got = fread(d->tschunk, 1, MUX_TS_CHUNK, d->fp);

			if (got == 0) {
				/* The last PES packet is only complete once
				 * the stream ends, so it arrives here. */
				d->ts_eof = true;
				ts_demuxer_flush(d->ts);
				continue;
			}
			ts_feed(d, d->tschunk, got);
		}
	}
}

/* ---------------------------------------------------------------------- */

void kd_demux_cfg_default(kd_demux_cfg *cfg)
{
	if (cfg == NULL)
		return;

	memset(cfg, 0, sizeof(*cfg));
	cfg->format = KD_MUX_FMT_AUTO;
	cfg->video_only = true;
	cfg->max_packet_size = MUX_DEFAULT_PACKET;
}

int kd_demux_open(kd_demux **out, const kd_demux_cfg *cfg)
{
	struct kd_demux *d;
	int ret;

	if (out == NULL || cfg == NULL || cfg->path == NULL)
		return KD_MUX_ERR_INVAL;

	*out = NULL;

	d = calloc(1, sizeof(*d));
	if (d == NULL)
		return KD_MUX_ERR_NOMEM;

	d->video_only = cfg->video_only;
	d->max_packet = cfg->max_packet_size != 0 ? cfg->max_packet_size :
						    MUX_DEFAULT_PACKET;

	d->fp = fopen(cfg->path, "rb");
	if (d->fp == NULL) {
		MUX_LOGE("cannot open %s", cfg->path);
		ret = KD_MUX_ERR_IO;
		goto fail;
	}

	d->fmt = cfg->format != KD_MUX_FMT_AUTO ? cfg->format :
						  mux_sniff_file(d->fp);
	if (d->fmt == KD_MUX_FMT_AUTO) {
		MUX_LOGE("%s is neither an mp4 nor a transport stream",
			 cfg->path);
		ret = KD_MUX_ERR_FORMAT;
		goto fail;
	}

	d->readcap = d->max_packet;
	d->readbuf = malloc(d->readcap);
	d->outcap = d->max_packet + MUX_ANNEXB_HEADROOM;
	d->out = malloc(d->outcap);
	if (d->readbuf == NULL || d->out == NULL) {
		ret = KD_MUX_ERR_NOMEM;
		goto fail;
	}

	ret = d->fmt == KD_MUX_FMT_TS ? open_ts(d) : open_mp4(d);
	if (ret != KD_MUX_OK)
		goto fail;

	*out = d;
	return KD_MUX_OK;

fail:
	kd_demux_close(d);
	return ret;
}

kd_mux_format kd_demux_format(const kd_demux *d)
{
	return d != NULL ? d->fmt : KD_MUX_FMT_AUTO;
}

unsigned kd_demux_track_count(const kd_demux *d)
{
	unsigned i, n = 0;

	if (d == NULL)
		return 0;

	for (i = 0; i < d->ntracks; i++) {
		if (d->priv[i].want)
			n++;
	}

	return n;
}

int kd_demux_get_track(const kd_demux *d, unsigned i, kd_mux_trackinfo *info)
{
	unsigned k, n = 0;

	if (d == NULL || info == NULL)
		return KD_MUX_ERR_INVAL;

	for (k = 0; k < d->ntracks; k++) {
		if (!d->priv[k].want)
			continue;
		if (n++ != i)
			continue;
		*info = d->tracks[k];
		return KD_MUX_OK;
	}

	return KD_MUX_ERR_INVAL;
}

int kd_demux_video_track(const kd_demux *d, kd_mux_trackinfo *info)
{
	unsigned i;

	if (d == NULL || info == NULL)
		return KD_MUX_ERR_INVAL;

	for (i = 0; i < d->ntracks; i++) {
		if (!d->priv[i].want)
			continue;
		if (d->tracks[i].type != KD_MUX_TRACK_VIDEO)
			continue;
		*info = d->tracks[i];
		return KD_MUX_OK;
	}

	return KD_MUX_ERR_FORMAT;
}

int kd_demux_read(kd_demux *d, kd_mux_packet *pkt)
{
	if (d == NULL || pkt == NULL)
		return KD_MUX_ERR_INVAL;

	return d->fmt == KD_MUX_FMT_TS ? read_ts(d, pkt) : read_mp4(d, pkt);
}

int kd_demux_seek(kd_demux *d, int64_t *us)
{
	int64_t ms;
	int ret;

	if (d == NULL || us == NULL)
		return KD_MUX_ERR_INVAL;

	/*
	 * TS has no index. Landing on a keyframe would mean scanning from
	 * wherever a byte estimate put us, and a seek that silently lands
	 * seconds away from what was asked for is worse than one that says it
	 * cannot. kd_demux_rewind() still works.
	 */
	if (d->fmt == KD_MUX_FMT_TS)
		return KD_MUX_ERR_STATE;

	ms = MUX_US_TO_MS(*us);
	ret = mov_reader_seek(d->mov, &ms);
	if (ret != 0) {
		MUX_LOGE("seeking to %lldus failed (%d)", (long long)*us, ret);
		return KD_MUX_ERR_IO;
	}

	*us = MUX_MS_TO_US(ms);
	return KD_MUX_OK;
}

int kd_demux_rewind(kd_demux *d)
{
	if (d == NULL)
		return KD_MUX_ERR_INVAL;

	if (d->fmt != KD_MUX_FMT_TS) {
		int64_t ms = 0;

		if (mov_reader_seek(d->mov, &ms) != 0)
			return KD_MUX_ERR_IO;
		return KD_MUX_OK;
	}

	/*
	 * A transport stream is rewound by starting a new parse at the top of
	 * the file: the demuxer carries half-assembled packets and a PMT, and
	 * none of that survives a jump.
	 */
	ts_queue_clear(d);
	if (d->ts != NULL)
		ts_demuxer_destroy(d->ts);
	d->ts = ts_demuxer_create(on_ts_packet, d);
	if (d->ts == NULL)
		return KD_MUX_ERR_NOMEM;

	d->ts_eof = false;
	d->tspartn = 0;
	if (fseek(d->fp, 0, SEEK_SET) != 0)
		return KD_MUX_ERR_IO;

	return KD_MUX_OK;
}

int64_t kd_demux_duration(const kd_demux *d)
{
	return d != NULL ? d->duration_us : 0;
}

unsigned long kd_demux_packets(const kd_demux *d)
{
	return d != NULL ? d->packets : 0;
}

unsigned long kd_demux_skipped(const kd_demux *d)
{
	return d != NULL ? d->skipped : 0;
}

void kd_demux_close(kd_demux *d)
{
	if (d == NULL)
		return;

	if (d->mov != NULL)
		mov_reader_destroy(d->mov);
	if (d->ts != NULL)
		ts_demuxer_destroy(d->ts);
	ts_queue_clear(d);

	if (d->fp != NULL)
		fclose(d->fp);

	free(d->tschunk);
	free(d->readbuf);
	free(d->out);
	free(d);
}
