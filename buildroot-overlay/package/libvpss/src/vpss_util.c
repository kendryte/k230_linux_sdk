/*
 * libvpss - logging, error strings and pixel format arithmetic.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdarg.h>
#include <stdio.h>

#include "vpss_internal.h"

kd_vpss_log_level vpss_log_level = KD_VPSS_LOG_ERROR;

void kd_vpss_set_log_level(kd_vpss_log_level level)
{
	vpss_log_level = level;
}

void vpss_log(kd_vpss_log_level level, const char *fmt, ...)
{
	static const char *const tag[] = { "", "error", "warn", "info", "debug" };
	va_list ap;

	if (level > vpss_log_level || level < KD_VPSS_LOG_ERROR ||
	    level > KD_VPSS_LOG_DEBUG)
		return;

	fprintf(stderr, "vpss %s: ", tag[level]);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

const char *kd_vpss_strerror(int err)
{
	switch (err) {
	case KD_VPSS_OK:
		return "ok";
	case KD_VPSS_ERR_AGAIN:
		return "nothing ready, try again";
	case KD_VPSS_ERR_INVAL:
		return "invalid argument";
	case KD_VPSS_ERR_NOMEM:
		return "out of memory";
	case KD_VPSS_ERR_IO:
		return "scale engine error";
	case KD_VPSS_ERR_NODEV:
		return "/dev/dw200 unavailable";
	case KD_VPSS_ERR_STATE:
		return "called at the wrong time";
	case KD_VPSS_ERR_PERM:
		return "permission denied, the scale engine needs root";
	default:
		return "unknown error";
	}
}

bool kd_vpss_fmt_can_be_input(kd_vpss_fmt fmt)
{
	/* The DDR read port understands these three and nothing else. */
	return fmt == KD_VPSS_FMT_NV12 || fmt == KD_VPSS_FMT_NV16 ||
	       fmt == KD_VPSS_FMT_YUYV;
}

unsigned kd_vpss_fmt_planes(kd_vpss_fmt fmt)
{
	switch (fmt) {
	case KD_VPSS_FMT_NV12:
	case KD_VPSS_FMT_NV16:
		return 2;
	case KD_VPSS_FMT_YUV444P:
	case KD_VPSS_FMT_RGB888P:
		return 3;
	case KD_VPSS_FMT_YUYV:
	case KD_VPSS_FMT_RGB888:
		return 1;
	default:
		return 0;
	}
}

unsigned vpss_fmt_row_bytes_per_pixel(kd_vpss_fmt fmt)
{
	switch (fmt) {
	case KD_VPSS_FMT_YUYV:
		return 2;
	case KD_VPSS_FMT_RGB888:
		return 3;
	default:
		/* Planar and semi-planar formats carry one luma or one colour
		 * component byte per pixel on the first line. */
		return 1;
	}
}

unsigned kd_vpss_default_stride(kd_vpss_fmt fmt, unsigned width)
{
	/*
	 * The sample count is aligned first and then scaled, not the other
	 * way round: the engine counts a packed line in samples, so the byte
	 * stride has to stay a whole number of them. Aligning width*3 instead
	 * would leave an RGB888 stride that does not divide by three, and the
	 * driver would reject it.
	 */
	unsigned samples = (width + DW200_STRIDE_ALIGN - 1) &
			   ~(DW200_STRIDE_ALIGN - 1u);

	return samples * vpss_fmt_row_bytes_per_pixel(fmt);
}

size_t kd_vpss_plane_sizes(kd_vpss_fmt fmt, unsigned stride, unsigned height,
			   size_t sizes[KD_VPSS_MAX_PLANES], unsigned *nplanes)
{
	size_t pixels = (size_t)stride * height;
	size_t total = 0;
	unsigned n, i;

	for (i = 0; i < KD_VPSS_MAX_PLANES; i++)
		sizes[i] = 0;

	/* Mirrors what the driver programs into the write ports. */
	switch (fmt) {
	case KD_VPSS_FMT_NV12:
		sizes[0] = pixels;
		sizes[1] = pixels / 2;
		break;
	case KD_VPSS_FMT_NV16:
		sizes[0] = pixels;
		sizes[1] = pixels;
		break;
	case KD_VPSS_FMT_YUYV:
	case KD_VPSS_FMT_RGB888:
		/* The stride already carries the bytes per pixel. */
		sizes[0] = pixels;
		break;
	case KD_VPSS_FMT_YUV444P:
	case KD_VPSS_FMT_RGB888P:
		sizes[0] = pixels;
		sizes[1] = pixels;
		sizes[2] = pixels;
		break;
	default:
		break;
	}

	n = kd_vpss_fmt_planes(fmt);
	for (i = 0; i < n; i++)
		total += sizes[i];

	if (nplanes)
		*nplanes = n;

	return total;
}

uint32_t vpss_fmt_to_dw200(kd_vpss_fmt fmt)
{
	switch (fmt) {
	case KD_VPSS_FMT_NV12:
		return DW200_FMT_YUV420SP;
	case KD_VPSS_FMT_NV16:
		return DW200_FMT_YUV422SP;
	case KD_VPSS_FMT_YUYV:
		return DW200_FMT_YUV422I;
	case KD_VPSS_FMT_YUV444P:
		return DW200_FMT_YUV444;
	case KD_VPSS_FMT_RGB888:
		return DW200_FMT_RGB888;
	case KD_VPSS_FMT_RGB888P:
		return DW200_FMT_RGB888P;
	default:
		return DW200_FMT_YUV420SP;
	}
}
