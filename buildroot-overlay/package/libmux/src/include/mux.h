/*
 * libmux - video container muxer and demuxer for K230 Linux
 *
 * A thin wrapper over ireader/media-server's libmov (MP4, fMP4), libmpeg
 * (MPEG-TS) and libflv (bitstream conversion). Plain C, no dependencies, does
 * not link ffmpeg.
 *
 * Three containers, both directions, one API:
 *
 *                    record                     play
 *     MP4      kd_mux_*  -> .mp4         .mp4  -> kd_demux_*
 *     fMP4     kd_mux_*  -> .mp4         .mp4  -> kd_demux_*
 *     TS       kd_mux_*  -> .ts          .ts   -> kd_demux_*
 *
 * Four things shape this API:
 *
 *   1. Everything is Annex B on the outside. TS carries start codes already,
 *      MP4 carries length prefixes, and making the caller care which one it
 *      opened would be a bug waiting to happen. The demuxer converts and
 *      glues the parameter sets in front of every keyframe, so what comes out
 *      is byte for byte the shape librtsp_client hands over - and the shape
 *      V4L2_PIX_FMT_H264 wants. The muxer converts the other way.
 *
 *   2. Timestamps are microseconds, always. Containers each have their own
 *      time scale (the mp4 on the bench here is 16000, not the 1000 one would
 *      guess), and a caller that has to ask is a caller that will one day
 *      forget.
 *
 *   3. pts and dts are both reported, and they are not the same number.
 *      Anything with B frames - which is most of what ffmpeg and phones
 *      produce - decodes in a different order from the one it displays in.
 *      Feed a decoder in the order the packets arrive and carry the pts
 *      through; getting this wrong looks like the picture playing backwards
 *      in little jerks.
 *
 *   4. The demuxer pulls. Both libraries underneath push through callbacks,
 *      which does not fit a polling loop, so the conversion happens here
 *      rather than in every application.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MUX_H
#define MUX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KD_MUX_VERSION_MAJOR 1
#define KD_MUX_VERSION_MINOR 0

/* ========================================================================
 * Error codes
 *
 * Every function returns int: KD_MUX_OK on success, negative on error.
 * KD_MUX_ERR_EOS is part of normal operation, not a failure.
 *
 * Spelled out rather than borrowed from vcodec.h because an application that
 * demuxes and decodes includes both headers.
 * ======================================================================== */

#define KD_MUX_OK 0
#define KD_MUX_ERR_EOS (-1) /* no more packets; not an error */
#define KD_MUX_ERR_INVAL (-2) /* bad argument */
#define KD_MUX_ERR_NOMEM (-3) /* out of memory */
#define KD_MUX_ERR_IO (-4) /* read, write or seek failed */
#define KD_MUX_ERR_FORMAT (-5) /* not a container this understands */
#define KD_MUX_ERR_CODEC (-6) /* a codec this container cannot carry */
#define KD_MUX_ERR_STATE (-7) /* called at the wrong time */

/** Turn an error code into a readable string. Static storage, do not free. */
const char *kd_mux_strerror(int err);

typedef enum {
	KD_MUX_LOG_NONE = 0,
	KD_MUX_LOG_ERROR,
	KD_MUX_LOG_WARN,
	KD_MUX_LOG_INFO,
	KD_MUX_LOG_DEBUG,
} kd_mux_log_level;

/** Set the log level, default KD_MUX_LOG_ERROR. Logs go to stderr. */
void kd_mux_set_log_level(kd_mux_log_level level);

/* ========================================================================
 * Containers and codecs
 * ======================================================================== */

typedef enum {
	/* Demuxer: sniff the file. Muxer: pick from the file name, .ts being
	 * TS and everything else MP4. */
	KD_MUX_FMT_AUTO = 0,

	/* One moov at the end (or the front, after a rewrite). Smallest, seeks
	 * best, and loses the whole file if the power goes before close. */
	KD_MUX_FMT_MP4,

	/* Split into fragments, each carrying its own small index. Costs a few
	 * percent in size and gives up nothing but the very last fragment when
	 * the power goes. Fragments are cut at keyframes, so how much that
	 * last one is worth follows the encoder's GOP, not a setting here. */
	KD_MUX_FMT_FMP4,

	/* 188 byte packets, no index at all. Cannot seek accurately, cannot be
	 * truncated into uselessness either. */
	KD_MUX_FMT_TS,
} kd_mux_format;

/** The container's usual file extension, e.g. "mp4". Never NULL. */
const char *kd_mux_format_name(kd_mux_format fmt);

typedef enum {
	KD_MUX_CODEC_H264 = 0,
	KD_MUX_CODEC_H265,
	KD_MUX_CODEC_AAC,
	KD_MUX_CODEC_G711A,
	KD_MUX_CODEC_G711U,
	KD_MUX_CODEC_OPUS,
	KD_MUX_CODEC_UNKNOWN,
} kd_mux_codec;

/** A readable name, e.g. "H.264". Never NULL. */
const char *kd_mux_codec_name(kd_mux_codec codec);

/** True for the codecs carried as Annex B, which are the ones the VPU
 *  decodes. Everything else is audio and has to go somewhere else. */
bool kd_mux_codec_is_video(kd_mux_codec codec);

typedef enum {
	KD_MUX_TRACK_VIDEO = 0,
	KD_MUX_TRACK_AUDIO,
} kd_mux_track_type;

/**
 * What one track carries.
 *
 * The video fields are set for KD_MUX_TRACK_VIDEO and the audio ones for
 * KD_MUX_TRACK_AUDIO; the others are left at zero.
 */
typedef struct {
	kd_mux_track_type type;
	kd_mux_codec codec;
	unsigned track; /* hand this to kd_mux_write_packet() */

	unsigned width;
	unsigned height;

	unsigned channels;
	unsigned sample_rate;
	unsigned bits_per_sample;
} kd_mux_trackinfo;

/* ========================================================================
 * One packet, in either direction
 *
 * Video payload is Annex B: every NAL carries a four byte start code, and a
 * keyframe carries the parameter sets in front of it. Audio is raw frames,
 * as the codec defines them.
 * ======================================================================== */

typedef struct {
	unsigned track;
	kd_mux_codec codec;

	const uint8_t *data;
	size_t size;

	/*
	 * Microseconds. @pts is when to show it, @dts when to decode it; they
	 * differ whenever the stream has B frames. Feed a decoder in the order
	 * packets arrive - which is dts order - and pass @pts through to be
	 * carried back out with the frame.
	 */
	int64_t pts;
	int64_t dts;

	bool keyframe;
} kd_mux_packet;

/* ========================================================================
 * Demuxer
 *
 * Short form, file to decoder:
 *
 *     kd_demux_cfg cfg;
 *     kd_demux_cfg_default(&cfg);
 *     cfg.path = "/root/test.mp4";
 *     kd_demux_open(&d, &cfg);
 *
 *     kd_demux_trackinfo ti;
 *     kd_demux_video_track(d, &ti);        // width, height, codec
 *
 *     kd_mux_packet pkt;
 *     while (kd_demux_read(d, &pkt) == KD_MUX_OK)
 *             kd_dec_send_stream(dec, pkt.data, pkt.size, pkt.pts,
 *                                KD_FLAG_END_OF_FRAME);
 *
 *     kd_demux_close(d);
 * ======================================================================== */

typedef struct kd_demux kd_demux;

typedef struct {
	const char *path;

	/* KD_MUX_FMT_AUTO sniffs the file, which is what you want. Naming a
	 * container only overrides the sniff; it never makes an unreadable
	 * file readable. */
	kd_mux_format format;

	/* Drop the audio tracks at open. The VPU decodes no audio, so a
	 * player that would only throw the packets away is better off never
	 * seeing them. On by default. */
	bool video_only;

	/* Largest packet to expect, 0 = 1MB. A packet bigger than this is
	 * skipped rather than truncated, because half a picture decodes into
	 * garbage that is hard to recognise as this. */
	size_t max_packet_size;
} kd_demux_cfg;

/** Fill in a default config. Always call it before setting fields, or fields
 *  added in a later version will hold garbage. */
void kd_demux_cfg_default(kd_demux_cfg *cfg);

int kd_demux_open(kd_demux **d, const kd_demux_cfg *cfg);

/** Which container it turned out to be. */
kd_mux_format kd_demux_format(const kd_demux *d);

/** How many tracks were kept - audio ones are already gone when
 *  cfg.video_only was set. */
unsigned kd_demux_track_count(const kd_demux *d);

int kd_demux_get_track(const kd_demux *d, unsigned i, kd_mux_trackinfo *info);

/**
 * The first video track, which is the one a player wants.
 *
 * Returns KD_MUX_ERR_FORMAT when the file has none. Width and height come
 * from the container's own header, so they are known before a single packet
 * is read - which is what lets a decoder be built at the right size the first
 * time instead of decoding a group of pictures to find out.
 */
int kd_demux_video_track(const kd_demux *d, kd_mux_trackinfo *info);

/**
 * Take the next packet.
 *
 * @pkt->data points into the demuxer and stays valid until the next call to
 * kd_demux_read() or kd_demux_seek(). Copy it if it has to outlive that; a
 * decoder that is fed synchronously does not.
 *
 * Returns KD_MUX_ERR_EOS at the end of the file, which is the normal way for
 * a file to end.
 */
int kd_demux_read(kd_demux *d, kd_mux_packet *pkt);

/**
 * Jump to @us microseconds, rounded back to a keyframe.
 *
 * @us is updated to where it actually landed, which can be several seconds
 * earlier - the keyframes in the file on the bench here are five seconds
 * apart.
 *
 * Returns KD_MUX_ERR_STATE for TS, which has no index: landing on a keyframe
 * would mean guessing a byte offset and scanning from it, and a seek that
 * silently ends up seconds away from what was asked for is worse than one
 * that says it cannot. kd_demux_rewind() works on every container.
 */
int kd_demux_seek(kd_demux *d, int64_t *us);

/** Back to the first packet. Cheaper and more reliable than seeking to 0,
 *  and it is what --loop wants. */
int kd_demux_rewind(kd_demux *d);

/** Total length in microseconds, 0 when the container does not say. */
int64_t kd_demux_duration(const kd_demux *d);

/** Packets handed out, and packets skipped for being unreadable. */
unsigned long kd_demux_packets(const kd_demux *d);
unsigned long kd_demux_skipped(const kd_demux *d);

void kd_demux_close(kd_demux *d);

/* ========================================================================
 * Muxer
 *
 * Short form, encoder to file:
 *
 *     kd_mux_cfg cfg;
 *     kd_mux_cfg_default(&cfg);
 *     cfg.path = "/sdcard/out.mp4";
 *     cfg.format = KD_MUX_FMT_FMP4;        // survives a power cut
 *     kd_mux_open(&m, &cfg);
 *
 *     kd_mux_trackinfo ti = { .type = KD_MUX_TRACK_VIDEO,
 *                             .codec = KD_MUX_CODEC_H264,
 *                             .width = 1920, .height = 1080 };
 *     unsigned track;
 *     kd_mux_add_track(m, &ti, &track);
 *
 *     // every encoder packet, Annex B, straight from kd_enc_get_stream()
 *     kd_mux_packet pkt = { .track = track, .data = p.data, .size = p.size,
 *                           .pts = p.pts, .dts = p.pts,
 *                           .keyframe = p.keyframe };
 *     kd_mux_write_packet(m, &pkt);
 *
 *     kd_mux_close(m);                     // writes the index
 *
 * The parameter sets are read out of the first keyframe, so there is nothing
 * to hand over separately and nothing to strip - write what the encoder gave
 * you.
 * ======================================================================== */

typedef struct kd_mux kd_mux;

typedef struct {
	const char *path;

	/* KD_MUX_FMT_AUTO picks from the extension: .ts is TS, anything else
	 * is MP4. Say KD_MUX_FMT_FMP4 to get fragments in a file still named
	 * .mp4, which is what a recorder that may lose power should do. */
	kd_mux_format format;

	/* Rewrite the file at close so the index sits in front of the data.
	 * MP4 only, and it costs a pass over the whole file. Worth it for
	 * something that will be served over HTTP, pointless for anything
	 * else - and no help at all against a power cut. */
	bool faststart;
} kd_mux_cfg;

/** Fill in a default config. */
void kd_mux_cfg_default(kd_mux_cfg *cfg);

int kd_mux_open(kd_mux **m, const kd_mux_cfg *cfg);

/**
 * Add a track and get the number to write packets with.
 *
 * All tracks must be added before the first kd_mux_write_packet(); a
 * container's header has to name them up front.
 *
 * @info->track is ignored on the way in and the number is returned through
 * @track.
 */
int kd_mux_add_track(kd_mux *m, const kd_mux_trackinfo *info, unsigned *track);

/**
 * Write one packet. Annex B for video, raw frames for audio.
 *
 * @pkt->dts may be left equal to @pkt->pts, which is right for everything the
 * K230 encoder produces - it emits no B frames.
 *
 * Timestamps must not go backwards on a track. A wall clock that steps
 * backwards is the usual cause, and an index built from one is unplayable, so
 * this rejects it with KD_MUX_ERR_INVAL rather than writing it down.
 */
int kd_mux_write_packet(kd_mux *m, const kd_mux_packet *pkt);

/** Packets written, and bytes on disk so far. */
unsigned long kd_mux_packets(const kd_mux *m);
uint64_t kd_mux_bytes(const kd_mux *m);

/**
 * Finish the file and close it.
 *
 * For MP4 this is where the index is written, so a process that is killed
 * before reaching it leaves an unplayable file. That is the container's
 * design, not a bug here - use KD_MUX_FMT_FMP4 or KD_MUX_FMT_TS if the power
 * may go.
 */
int kd_mux_close(kd_mux *m);

#ifdef __cplusplus
}
#endif

#endif /* MUX_H */
