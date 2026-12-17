/*
 * Dumb buffers, straight off the DRM device. See drmbuf.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "drmbuf.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <xf86drm.h>

int drmbuf_alloc(int drm_fd, unsigned width, unsigned height,
		 struct drmbuf *out)
{
	struct drm_mode_create_dumb creq;
	struct drm_prime_handle prime;
	struct drm_mode_destroy_dumb destroy;

	if (out == NULL || width == 0 || height == 0)
		return -EINVAL;

	memset(out, 0, sizeof(*out));
	out->fd = -1;

	memset(&creq, 0, sizeof(creq));
	creq.width = width;
	creq.height = height;
	creq.bpp = 8;
	if (drmIoctl(drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
		fprintf(stderr, "drmbuf: allocating %u x %u bytes failed: %s\n",
			width, height, strerror(errno));
		return -errno;
	}

	/*
	 * Everything downstream - the decoder's plane stride, the 2D engine's
	 * fixed bytes per line, the framebuffer handed to DRM - assumes the
	 * line is exactly as long as it was asked for. A driver that padded
	 * would shear the picture rather than fail, so refuse here instead.
	 */
	if (creq.pitch != width) {
		fprintf(stderr,
			"drmbuf: asked for a line of %u bytes and DRM made it "
			"%u, which would shear every picture\n",
			width, creq.pitch);
		goto free_dumb;
	}

	memset(&prime, 0, sizeof(prime));
	prime.fd = -1;
	prime.handle = creq.handle;
	if (drmIoctl(drm_fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime) < 0) {
		fprintf(stderr, "drmbuf: exporting the buffer failed: %s\n",
			strerror(errno));
		goto free_dumb;
	}

	out->handle = creq.handle;
	out->pitch = creq.pitch;
	out->size = creq.size;
	out->fd = prime.fd;
	out->map = NULL;
	out->width = width;
	out->height = height;
	return 0;

free_dumb:
	memset(&destroy, 0, sizeof(destroy));
	destroy.handle = creq.handle;
	drmIoctl(drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
	return -EINVAL;
}

int drmbuf_map(int drm_fd, struct drmbuf *b)
{
	struct drm_mode_map_dumb mreq;
	void *m;

	if (b == NULL || b->handle == 0)
		return -EINVAL;
	if (b->map != NULL)
		return 0;

	memset(&mreq, 0, sizeof(mreq));
	mreq.handle = b->handle;
	if (drmIoctl(drm_fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
		fprintf(stderr, "drmbuf: map ioctl failed: %s\n",
			strerror(errno));
		return -errno;
	}

	m = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, drm_fd,
		 mreq.offset);
	if (m == MAP_FAILED) {
		fprintf(stderr, "drmbuf: mmap failed: %s\n", strerror(errno));
		return -errno;
	}

	b->map = m;
	return 0;
}

void drmbuf_free(int drm_fd, struct drmbuf *b)
{
	struct drm_mode_destroy_dumb destroy;

	if (b == NULL || b->handle == 0)
		return;

	if (b->map != NULL) {
		munmap(b->map, b->size);
		b->map = NULL;
	}
	if (b->fd >= 0) {
		close(b->fd);
		b->fd = -1;
	}

	memset(&destroy, 0, sizeof(destroy));
	destroy.handle = b->handle;
	drmIoctl(drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
	b->handle = 0;
}
