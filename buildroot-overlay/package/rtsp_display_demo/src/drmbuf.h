/*
 * Dumb buffers, straight off the DRM device.
 *
 * Everything in this demo that the hardware touches has to be physically
 * contiguous: the VPU imports scatter-gather, but the 2D engine and the
 * display controller do not, so whoever allocates has to be the strictest of
 * the three. On K230 that is DRM.
 *
 * The display package allocates too, but only through a struct display_plane,
 * which means a plane of the right fourcc has to exist first. There are only
 * three NV12 planes and up to six channels, so the decoder frames of a channel
 * that goes through the 2D engine have nowhere to come from. This allocates on
 * the raw DRM fd instead, with no plane involved.
 *
 * Buffers are always 8 bits per pixel, so @width is a byte count. canaan's
 * dumb_create does pitch = width * bpp / 8 with no further alignment, which is
 * what lets a plane of an arbitrary stride be allocated by asking for that
 * stride as the width. drmbuf_alloc() checks that the pitch really did come
 * back equal to the width and fails if it did not.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef DRMBUF_H
#define DRMBUF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct drmbuf {
	uint32_t handle;
	uint32_t pitch; /* bytes per line, equal to the width asked for */
	size_t size;
	int fd; /* dmabuf, owned by the drmbuf */
	void *map; /* NULL until drmbuf_map() */
	unsigned width; /* bytes */
	unsigned height; /* lines */
};

/**
 * Allocate @width x @height bytes and export it as a dmabuf.
 *
 * Returns 0, or a negative errno after explaining itself on stderr.
 */
int drmbuf_alloc(int drm_fd, unsigned width, unsigned height,
		 struct drmbuf *out);

/**
 * Map it for the CPU. Uncached memory on this chip - about 95 MB/s to read -
 * so this is for one-off checks, never for a per-frame pass over the picture.
 */
int drmbuf_map(int drm_fd, struct drmbuf *b);

void drmbuf_free(int drm_fd, struct drmbuf *b);

#ifdef __cplusplus
}
#endif

#endif /* DRMBUF_H */
