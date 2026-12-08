/*
 * Shared between the three translation units of libmux.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MUX_INTERNAL_H
#define MUX_INTERNAL_H

#include <stdio.h>

#include "mux.h"

/* ---- logging ---------------------------------------------------------- */

extern kd_mux_log_level kd_mux_log;

void kd_mux_logf(kd_mux_log_level level, const char *fmt, ...);

#define MUX_LOGE(...) kd_mux_logf(KD_MUX_LOG_ERROR, __VA_ARGS__)
#define MUX_LOGW(...) kd_mux_logf(KD_MUX_LOG_WARN, __VA_ARGS__)
#define MUX_LOGI(...) kd_mux_logf(KD_MUX_LOG_INFO, __VA_ARGS__)
#define MUX_LOGD(...) kd_mux_logf(KD_MUX_LOG_DEBUG, __VA_ARGS__)

/* ---- time ------------------------------------------------------------- */

/*
 * The API speaks microseconds; the two libraries underneath do not.
 *
 * libmov takes and returns milliseconds, so a microsecond timestamp loses its
 * last three digits on the way into an mp4. At 30fps the frame interval is
 * 33333us and a millisecond of rounding is a thousandth of that - it does not
 * accumulate, because each timestamp is converted from the original rather
 * than from the one before.
 *
 * libmpeg uses the MPEG system clock, 90kHz.
 */
#define MUX_US_TO_MS(us) ((us) / 1000)
#define MUX_MS_TO_US(ms) ((int64_t)(ms) * 1000)
#define MUX_US_TO_90K(us) ((us) * 9 / 100)
#define MUX_90K_TO_US(v) ((int64_t)(v) * 100 / 9)

/* ---- containers ------------------------------------------------------- */

/**
 * Work out what a file is by looking at it.
 *
 * ISO-BMFF puts a box type at offset 4 - "ftyp" normally, but a file that was
 * cut off before its header can start straight in on "moov" or "moof". TS has
 * no header at all, only a 0x47 at the start of every 188 byte packet, so it
 * is recognised by that pattern repeating rather than by any one byte.
 *
 * Returns KD_MUX_FMT_AUTO when it is neither.
 */
kd_mux_format mux_sniff_file(FILE *fp);

/** Pick a container from a file name, for the muxer. Never AUTO: anything
 *  that is not .ts is MP4. */
kd_mux_format mux_format_from_path(const char *path);

/* ---- codec id mapping ------------------------------------------------- */

/* Both directions for both libraries. 0 means "no equivalent". */
uint8_t mux_codec_to_mov(kd_mux_codec codec);
kd_mux_codec mux_codec_from_mov(uint8_t object);
int mux_codec_to_psi(kd_mux_codec codec);
kd_mux_codec mux_codec_from_psi(int codecid);

/* Public under its kd_ name; the short one is what the sources use. */
#define mux_codec_is_video kd_mux_codec_is_video

/* ---- picture size from the bitstream ---------------------------------- */

/**
 * Find a parameter set in an Annex B access unit and read the picture size
 * out of it. Only the TS path needs this; an mp4 states the size in its own
 * header. Returns 0 on success, -1 when there is no usable SPS.
 */
int mux_sps_parse(const uint8_t *data, size_t size, int h265, unsigned *width,
		  unsigned *height);

#endif /* MUX_INTERNAL_H */
