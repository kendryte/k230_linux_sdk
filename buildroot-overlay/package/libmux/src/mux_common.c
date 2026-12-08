/*
 * Error strings, logging, container sniffing and codec id mapping.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mux_internal.h"

#include <stdarg.h>
#include <string.h>
#include <strings.h>

#include <mov-format.h>
#include <mpeg-proto.h>

kd_mux_log_level kd_mux_log = KD_MUX_LOG_ERROR;

void kd_mux_set_log_level(kd_mux_log_level level)
{
	kd_mux_log = level;
}

void kd_mux_logf(kd_mux_log_level level, const char *fmt, ...)
{
	va_list ap;

	if (level > kd_mux_log)
		return;

	fputs("mux: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

const char *kd_mux_strerror(int err)
{
	switch (err) {
	case KD_MUX_OK:
		return "ok";
	case KD_MUX_ERR_EOS:
		return "end of stream";
	case KD_MUX_ERR_INVAL:
		return "invalid argument";
	case KD_MUX_ERR_NOMEM:
		return "out of memory";
	case KD_MUX_ERR_IO:
		return "file read, write or seek failed";
	case KD_MUX_ERR_FORMAT:
		return "not a container this understands";
	case KD_MUX_ERR_CODEC:
		return "this container cannot carry that codec";
	case KD_MUX_ERR_STATE:
		return "called at the wrong time";
	default:
		return "unknown error";
	}
}

const char *kd_mux_format_name(kd_mux_format fmt)
{
	switch (fmt) {
	case KD_MUX_FMT_MP4:
		return "mp4";
	case KD_MUX_FMT_FMP4:
		return "fmp4";
	case KD_MUX_FMT_TS:
		return "ts";
	default:
		return "auto";
	}
}

const char *kd_mux_codec_name(kd_mux_codec codec)
{
	switch (codec) {
	case KD_MUX_CODEC_H264:
		return "H.264";
	case KD_MUX_CODEC_H265:
		return "H.265";
	case KD_MUX_CODEC_AAC:
		return "AAC";
	case KD_MUX_CODEC_G711A:
		return "G.711A";
	case KD_MUX_CODEC_G711U:
		return "G.711U";
	case KD_MUX_CODEC_OPUS:
		return "Opus";
	default:
		return "unknown";
	}
}

bool kd_mux_codec_is_video(kd_mux_codec codec)
{
	return codec == KD_MUX_CODEC_H264 || codec == KD_MUX_CODEC_H265;
}

/* ---------------------------------------------------------------------- */

/*
 * TS has no magic number, only a 0x47 every 188 bytes. One 0x47 proves
 * nothing - it is a perfectly ordinary byte to find at the start of anything
 * - so this wants to see the pattern hold several packets deep before it
 * believes it.
 */
#define TS_PACKET 188
#define TS_PROBE_PACKETS 4

static bool looks_like_ts(const unsigned char *buf, size_t n)
{
	unsigned i;

	if (n < TS_PACKET * TS_PROBE_PACKETS)
		return false;

	for (i = 0; i < TS_PROBE_PACKETS; i++) {
		if (buf[i * TS_PACKET] != 0x47)
			return false;
	}

	return true;
}

kd_mux_format mux_sniff_file(FILE *fp)
{
	unsigned char buf[TS_PACKET * TS_PROBE_PACKETS];
	size_t n;

	if (fseek(fp, 0, SEEK_SET) != 0)
		return KD_MUX_FMT_AUTO;

	n = fread(buf, 1, sizeof(buf), fp);
	if (fseek(fp, 0, SEEK_SET) != 0)
		return KD_MUX_FMT_AUTO;

	if (n >= 8) {
		const unsigned char *t = buf + 4;

		/*
		 * Reported as MP4 whether or not it is fragmented: the reader
		 * is the same one either way, and a file that mixes a plain
		 * moov with later moof fragments is legal. The distinction
		 * only matters to the writer.
		 */
		if (memcmp(t, "ftyp", 4) == 0 || memcmp(t, "moov", 4) == 0 ||
		    memcmp(t, "styp", 4) == 0 || memcmp(t, "moof", 4) == 0 ||
		    memcmp(t, "free", 4) == 0 || memcmp(t, "skip", 4) == 0 ||
		    memcmp(t, "mdat", 4) == 0 || memcmp(t, "wide", 4) == 0)
			return KD_MUX_FMT_MP4;
	}

	if (looks_like_ts(buf, n))
		return KD_MUX_FMT_TS;

	return KD_MUX_FMT_AUTO;
}

kd_mux_format mux_format_from_path(const char *path)
{
	const char *dot;

	if (path == NULL)
		return KD_MUX_FMT_MP4;

	dot = strrchr(path, '.');
	if (dot != NULL &&
	    (strcasecmp(dot, ".ts") == 0 || strcasecmp(dot, ".m2ts") == 0))
		return KD_MUX_FMT_TS;

	return KD_MUX_FMT_MP4;
}

/* ---------------------------------------------------------------------- */

uint8_t mux_codec_to_mov(kd_mux_codec codec)
{
	switch (codec) {
	case KD_MUX_CODEC_H264:
		return MOV_OBJECT_H264;
	case KD_MUX_CODEC_H265:
		return MOV_OBJECT_H265;
	case KD_MUX_CODEC_AAC:
		return MOV_OBJECT_AAC;
	case KD_MUX_CODEC_G711A:
		return MOV_OBJECT_G711a;
	case KD_MUX_CODEC_G711U:
		return MOV_OBJECT_G711u;
	case KD_MUX_CODEC_OPUS:
		return MOV_OBJECT_OPUS;
	default:
		return 0;
	}
}

kd_mux_codec mux_codec_from_mov(uint8_t object)
{
	switch (object) {
	case MOV_OBJECT_H264:
		return KD_MUX_CODEC_H264;
	case MOV_OBJECT_H265:
		return KD_MUX_CODEC_H265;
	/* An mp4 may name the profile instead of the bare codec; all three
	 * are the same bitstream to anything downstream of here. */
	case MOV_OBJECT_AAC:
	case MOV_OBJECT_AAC_MAIN:
	case MOV_OBJECT_AAC_LC:
	case MOV_OBJECT_AAC_SSR:
		return KD_MUX_CODEC_AAC;
	case MOV_OBJECT_G711a:
		return KD_MUX_CODEC_G711A;
	case MOV_OBJECT_G711u:
		return KD_MUX_CODEC_G711U;
	case MOV_OBJECT_OPUS:
		return KD_MUX_CODEC_OPUS;
	default:
		return KD_MUX_CODEC_UNKNOWN;
	}
}

int mux_codec_to_psi(kd_mux_codec codec)
{
	switch (codec) {
	case KD_MUX_CODEC_H264:
		return PSI_STREAM_H264;
	case KD_MUX_CODEC_H265:
		return PSI_STREAM_H265;
	case KD_MUX_CODEC_AAC:
		return PSI_STREAM_AAC;
	case KD_MUX_CODEC_G711A:
		return PSI_STREAM_AUDIO_G711A;
	case KD_MUX_CODEC_G711U:
		return PSI_STREAM_AUDIO_G711U;
	case KD_MUX_CODEC_OPUS:
		return PSI_STREAM_AUDIO_OPUS;
	default:
		return 0;
	}
}

kd_mux_codec mux_codec_from_psi(int codecid)
{
	switch (codecid) {
	case PSI_STREAM_H264:
		return KD_MUX_CODEC_H264;
	case PSI_STREAM_H265:
		return KD_MUX_CODEC_H265;
	case PSI_STREAM_AAC:
		return KD_MUX_CODEC_AAC;
	case PSI_STREAM_AUDIO_G711A:
		return KD_MUX_CODEC_G711A;
	case PSI_STREAM_AUDIO_G711U:
		return KD_MUX_CODEC_G711U;
	case PSI_STREAM_AUDIO_OPUS:
		return KD_MUX_CODEC_OPUS;
	default:
		return KD_MUX_CODEC_UNKNOWN;
	}
}
