/*
 * NV12 to RGB, on the K230's 2D engine. See csc2d.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "csc2d.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/videodev2.h>

#include <nonai2d-v4l2-controls.h>

#define CSC2D_MAX_BUFFERS 16
#define CSC2D_MAX_PLANES 3

#define SRC_TYPE V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define DST_TYPE V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE

struct csc2d_slot {
	int fd[CSC2D_MAX_PLANES];
	size_t size[CSC2D_MAX_PLANES];
	unsigned nplanes;
	bool bound;
};

struct csc2d {
	int fd;
	char dev[64];

	unsigned width;
	unsigned height;
	uint32_t dst_fourcc;

	unsigned src_nplanes;
	size_t src_plane_size[CSC2D_MAX_PLANES];

	unsigned dst_bytesperline;
	size_t dst_size;

	unsigned nsrc;
	unsigned ndst;
	struct csc2d_slot src[CSC2D_MAX_BUFFERS];
	struct csc2d_slot dst[CSC2D_MAX_BUFFERS];

	bool streaming;
	unsigned long passes;
};

static int csc2d_ioctl(int fd, unsigned long req, void *arg)
{
	int ret;

	do {
		ret = ioctl(fd, req, arg);
	} while (ret < 0 && errno == EINTR);

	return ret;
}

static const char *fourcc_name(uint32_t f)
{
	static char buf[8];

	buf[0] = (char)(f & 0xff);
	buf[1] = (char)((f >> 8) & 0xff);
	buf[2] = (char)((f >> 16) & 0xff);
	buf[3] = (char)((f >> 24) & 0xff);
	buf[4] = '\0';
	return buf;
}

/*
 * The mode has to be chosen before the formats: picking it afterwards leaves
 * the channel configured for whatever the default was.
 */
static int csc2d_set_mode(struct csc2d *c)
{
	struct v4l2_control ctrl;

	memset(&ctrl, 0, sizeof(ctrl));
	ctrl.id = V4L2_CID_USER_NONAI2D_MODE;
	ctrl.value = NONAI2D_MODE_CSC;

	if (csc2d_ioctl(c->fd, VIDIOC_S_CTRL, &ctrl) < 0) {
		fprintf(stderr,
			"csc2d: selecting colour conversion mode failed: %s\n",
			strerror(errno));
		return -EIO;
	}

	return 0;
}

/*
 * S_FMT on this driver never fails. An unknown fourcc is quietly replaced
 * with the first one in its table and an oversized picture is quietly
 * clamped, so the only way to know what was actually set is to look at what
 * came back.
 */
static int csc2d_set_format(struct csc2d *c, enum v4l2_buf_type type,
			    uint32_t fourcc, unsigned nplanes,
			    struct v4l2_pix_format_mplane *out)
{
	struct v4l2_format f;
	struct v4l2_pix_format_mplane *p = &f.fmt.pix_mp;
	const char *side = type == SRC_TYPE ? "source" : "destination";

	memset(&f, 0, sizeof(f));
	f.type = type;
	p->width = c->width;
	p->height = c->height;
	p->pixelformat = fourcc;
	p->field = V4L2_FIELD_NONE;
	p->num_planes = nplanes;

	if (csc2d_ioctl(c->fd, VIDIOC_S_FMT, &f) < 0) {
		fprintf(stderr, "csc2d: S_FMT on the %s failed: %s\n", side,
			strerror(errno));
		return -EIO;
	}

	if (p->pixelformat != fourcc || p->width != c->width ||
	    p->height != c->height || p->num_planes != nplanes) {
		fprintf(stderr,
			"csc2d: asked for %ux%u %s in %u plane(s) but the "
			"driver gave %ux%u %s in %u\n",
			c->width, c->height, fourcc_name(fourcc), nplanes,
			p->width, p->height, fourcc_name(p->pixelformat),
			p->num_planes);
		return -EINVAL;
	}

	*out = *p;
	return 0;
}

static int csc2d_reqbufs(struct csc2d *c, enum v4l2_buf_type type,
			 unsigned count)
{
	struct v4l2_requestbuffers req;

	memset(&req, 0, sizeof(req));
	req.type = type;
	req.memory = V4L2_MEMORY_DMABUF;
	req.count = count;

	if (csc2d_ioctl(c->fd, VIDIOC_REQBUFS, &req) < 0) {
		fprintf(stderr, "csc2d: REQBUFS %u on the %s failed: %s\n",
			count, type == SRC_TYPE ? "source" : "destination",
			strerror(errno));
		return -EIO;
	}

	if (req.count < count) {
		fprintf(stderr, "csc2d: asked for %u %s buffers, got %u\n",
			count, type == SRC_TYPE ? "source" : "destination",
			req.count);
		return -ENOMEM;
	}

	return 0;
}

struct csc2d *csc2d_open(const char *dev, unsigned width, unsigned height,
			 uint32_t dst_fourcc, unsigned nsrc, unsigned ndst)
{
	struct v4l2_pix_format_mplane src_fmt, dst_fmt;
	struct csc2d *c;
	unsigned i;

	if (dev == NULL || width == 0 || height == 0 || nsrc == 0 ||
	    ndst == 0 || nsrc > CSC2D_MAX_BUFFERS || ndst > CSC2D_MAX_BUFFERS) {
		fprintf(stderr, "csc2d: bad arguments\n");
		return NULL;
	}

	c = calloc(1, sizeof(*c));
	if (c == NULL)
		return NULL;

	c->fd = open(dev, O_RDWR | O_CLOEXEC);
	if (c->fd < 0) {
		fprintf(stderr, "csc2d: opening %s failed: %s\n", dev,
			strerror(errno));
		free(c);
		return NULL;
	}

	snprintf(c->dev, sizeof(c->dev), "%s", dev);
	c->width = width;
	c->height = height;
	c->dst_fourcc = dst_fourcc;
	c->nsrc = nsrc;
	c->ndst = ndst;

	for (i = 0; i < CSC2D_MAX_BUFFERS; i++) {
		unsigned p;

		for (p = 0; p < CSC2D_MAX_PLANES; p++) {
			c->src[i].fd[p] = -1;
			c->dst[i].fd[p] = -1;
		}
	}

	if (csc2d_set_mode(c) != 0)
		goto fail;

	/* NV12 is two planes on this driver, which is also how the decoder
	 * hands a frame out: one dmabuf for luma, one for chroma. */
	if (csc2d_set_format(c, SRC_TYPE, V4L2_PIX_FMT_NV12, 2, &src_fmt) != 0)
		goto fail;
	if (csc2d_set_format(c, DST_TYPE, dst_fourcc, 1, &dst_fmt) != 0)
		goto fail;

	c->src_nplanes = src_fmt.num_planes;
	for (i = 0; i < c->src_nplanes && i < CSC2D_MAX_PLANES; i++)
		c->src_plane_size[i] = src_fmt.plane_fmt[i].sizeimage;

	c->dst_bytesperline = dst_fmt.plane_fmt[0].bytesperline;
	c->dst_size = dst_fmt.plane_fmt[0].sizeimage;

	if (csc2d_reqbufs(c, SRC_TYPE, nsrc) != 0)
		goto fail;
	if (csc2d_reqbufs(c, DST_TYPE, ndst) != 0)
		goto fail;

	return c;

fail:
	close(c->fd);
	free(c);
	return NULL;
}

unsigned csc2d_dst_bytesperline(const struct csc2d *c)
{
	return c != NULL ? c->dst_bytesperline : 0;
}

size_t csc2d_dst_size(const struct csc2d *c)
{
	return c != NULL ? c->dst_size : 0;
}

const char *csc2d_dev(const struct csc2d *c)
{
	return c != NULL ? c->dev : "";
}

unsigned long csc2d_passes(const struct csc2d *c)
{
	return c != NULL ? c->passes : 0;
}

int csc2d_bind_src(struct csc2d *c, unsigned index, const int *fds,
		   const size_t *sizes, unsigned nplanes)
{
	unsigned p;

	if (c == NULL || index >= c->nsrc || fds == NULL || sizes == NULL)
		return -EINVAL;

	if (nplanes != c->src_nplanes) {
		fprintf(stderr,
			"csc2d: the engine wants an NV12 frame in %u plane(s) "
			"and the decoder hands out %u\n",
			c->src_nplanes, nplanes);
		return -EINVAL;
	}

	for (p = 0; p < nplanes; p++) {
		if (fds[p] < 0)
			return -EINVAL;
		if (sizes[p] < c->src_plane_size[p]) {
			fprintf(stderr,
				"csc2d: plane %u of a %ux%u frame is %zu bytes "
				"and this one is %zu\n",
				p, c->width, c->height, c->src_plane_size[p],
				sizes[p]);
			return -EINVAL;
		}
		c->src[index].fd[p] = fds[p];
		c->src[index].size[p] = sizes[p];
	}

	c->src[index].nplanes = nplanes;
	c->src[index].bound = true;
	return 0;
}

int csc2d_bind_dst(struct csc2d *c, unsigned index, int fd, size_t size)
{
	if (c == NULL || index >= c->ndst || fd < 0)
		return -EINVAL;

	if (size < c->dst_size) {
		fprintf(stderr,
			"csc2d: a converted %ux%u frame is %zu bytes and this "
			"one is %zu\n",
			c->width, c->height, c->dst_size, size);
		return -EINVAL;
	}

	c->dst[index].fd[0] = fd;
	c->dst[index].size[0] = size;
	c->dst[index].nplanes = 1;
	c->dst[index].bound = true;
	return 0;
}

int csc2d_start(struct csc2d *c)
{
	uint32_t type;
	unsigned i;

	if (c == NULL)
		return -EINVAL;
	if (c->streaming)
		return 0;

	for (i = 0; i < c->nsrc; i++) {
		if (!c->src[i].bound) {
			fprintf(stderr,
				"csc2d: source frame %u was never bound\n", i);
			return -EINVAL;
		}
	}
	for (i = 0; i < c->ndst; i++) {
		if (!c->dst[i].bound) {
			fprintf(stderr,
				"csc2d: destination frame %u was never bound\n",
				i);
			return -EINVAL;
		}
	}

	type = SRC_TYPE;
	if (csc2d_ioctl(c->fd, VIDIOC_STREAMON, &type) < 0) {
		fprintf(stderr, "csc2d: STREAMON on the source failed: %s\n",
			strerror(errno));
		return -EIO;
	}

	type = DST_TYPE;
	if (csc2d_ioctl(c->fd, VIDIOC_STREAMON, &type) < 0) {
		fprintf(stderr,
			"csc2d: STREAMON on the destination failed: %s\n",
			strerror(errno));
		type = SRC_TYPE;
		csc2d_ioctl(c->fd, VIDIOC_STREAMOFF, &type);
		return -EIO;
	}

	c->streaming = true;
	return 0;
}

static int csc2d_qbuf(struct csc2d *c, enum v4l2_buf_type type,
		      const struct csc2d_slot *slot, unsigned index)
{
	struct v4l2_buffer buf;
	struct v4l2_plane planes[CSC2D_MAX_PLANES];
	unsigned p;

	memset(&buf, 0, sizeof(buf));
	memset(planes, 0, sizeof(planes));

	buf.type = type;
	buf.memory = V4L2_MEMORY_DMABUF;
	buf.index = index;
	buf.length = slot->nplanes;
	buf.m.planes = planes;
	buf.field = V4L2_FIELD_NONE;

	for (p = 0; p < slot->nplanes; p++) {
		planes[p].m.fd = slot->fd[p];
		planes[p].length = slot->size[p];
		planes[p].bytesused = slot->size[p];
		planes[p].data_offset = 0;
	}

	if (csc2d_ioctl(c->fd, VIDIOC_QBUF, &buf) < 0) {
		fprintf(stderr, "csc2d: QBUF of %s frame %u failed: %s\n",
			type == SRC_TYPE ? "source" : "destination", index,
			strerror(errno));
		return -EIO;
	}

	return 0;
}

static int csc2d_dqbuf(struct csc2d *c, enum v4l2_buf_type type,
		       unsigned nplanes)
{
	struct v4l2_buffer buf;
	struct v4l2_plane planes[CSC2D_MAX_PLANES];

	memset(&buf, 0, sizeof(buf));
	memset(planes, 0, sizeof(planes));

	buf.type = type;
	buf.memory = V4L2_MEMORY_DMABUF;
	buf.length = nplanes;
	buf.m.planes = planes;

	if (csc2d_ioctl(c->fd, VIDIOC_DQBUF, &buf) < 0) {
		fprintf(stderr, "csc2d: DQBUF of a %s frame failed: %s\n",
			type == SRC_TYPE ? "source" : "destination",
			strerror(errno));
		return -EIO;
	}

	return 0;
}

int csc2d_run(struct csc2d *c, unsigned src, unsigned dst, int timeout_ms)
{
	struct pollfd pfd;
	int ret;

	if (c == NULL || src >= c->nsrc || dst >= c->ndst)
		return -EINVAL;
	if (!c->streaming) {
		fprintf(stderr, "csc2d: csc2d_start() was never called\n");
		return -EINVAL;
	}

	if (csc2d_qbuf(c, SRC_TYPE, &c->src[src], src) != 0)
		return -EIO;
	if (csc2d_qbuf(c, DST_TYPE, &c->dst[dst], dst) != 0) {
		/* Take the source back out again so the queues stay level */
		csc2d_dqbuf(c, SRC_TYPE, c->src_nplanes);
		return -EIO;
	}

	memset(&pfd, 0, sizeof(pfd));
	pfd.fd = c->fd;
	pfd.events = POLLIN;

	do {
		ret = poll(&pfd, 1, timeout_ms);
	} while (ret < 0 && errno == EINTR);

	if (ret <= 0) {
		fprintf(stderr,
			"csc2d: the engine did not finish a %ux%u frame within "
			"%d ms\n",
			c->width, c->height, timeout_ms);
		return ret == 0 ? -ETIMEDOUT : -EIO;
	}

	/* The job is one unit of work: by the time the converted frame is
	 * ready the source has been read, so both come back together. */
	if (csc2d_dqbuf(c, DST_TYPE, 1) != 0)
		return -EIO;
	if (csc2d_dqbuf(c, SRC_TYPE, c->src_nplanes) != 0)
		return -EIO;

	c->passes++;
	return 0;
}

void csc2d_close(struct csc2d *c)
{
	uint32_t type;

	if (c == NULL)
		return;

	if (c->streaming) {
		type = SRC_TYPE;
		csc2d_ioctl(c->fd, VIDIOC_STREAMOFF, &type);
		type = DST_TYPE;
		csc2d_ioctl(c->fd, VIDIOC_STREAMOFF, &type);
	}

	close(c->fd);
	free(c);
}
