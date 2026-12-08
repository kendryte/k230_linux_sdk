/*
 * libvpss - groups and channels.
 *
 * A group owns one input stream and the channels hanging off it. Everything
 * that touches the engine happens inside kd_vpss_put_frame(), between taking
 * the device lock and releasing it, so two groups never have a frame in the
 * engine at the same time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#include "vpss_internal.h"

/* How long to wait for one frame before declaring the engine stuck. 1080p
 * into three outputs takes about a millisecond. */
#define VPSS_FRAME_TIMEOUT_MS 500

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static void vpss_buf_init(struct vpss_buf *b)
{
	unsigned i;

	memset(b, 0, sizeof(*b));
	for (i = 0; i < KD_VPSS_MAX_PLANES; i++)
		b->fd[i] = -1;
}

/** Fill a buffer description from an explicit plane list. */
static int vpss_buf_set_planes(struct vpss_buf *b, kd_vpss_fmt fmt,
			       unsigned stride, unsigned height,
			       const kd_vpss_plane *planes, unsigned nplanes)
{
	size_t sizes[KD_VPSS_MAX_PLANES];
	unsigned want, i;

	kd_vpss_plane_sizes(fmt, stride, height, sizes, &want);
	if (nplanes != want) {
		VPSS_ERR("format wants %u planes, got %u", want, nplanes);
		return KD_VPSS_ERR_INVAL;
	}

	for (i = 0; i < nplanes; i++) {
		if (planes[i].fd < 0) {
			VPSS_ERR("plane %u has no dmabuf fd", i);
			return KD_VPSS_ERR_INVAL;
		}
		b->fd[i] = planes[i].fd;
		b->offset[i] = planes[i].offset;
		b->size[i] = planes[i].size ? planes[i].size : sizes[i];
	}

	b->nplanes = nplanes;
	b->committed = true;

	return KD_VPSS_OK;
}

/** Fill a buffer description for a frame packed into a single dmabuf. */
static int vpss_buf_set_single(struct vpss_buf *b, kd_vpss_fmt fmt,
			       unsigned stride, unsigned height, int fd)
{
	size_t sizes[KD_VPSS_MAX_PLANES];
	size_t offset = 0;
	unsigned n, i;

	if (fd < 0) {
		VPSS_ERR("no dmabuf fd");
		return KD_VPSS_ERR_INVAL;
	}

	kd_vpss_plane_sizes(fmt, stride, height, sizes, &n);

	for (i = 0; i < n; i++) {
		b->fd[i] = fd;
		b->offset[i] = offset;
		b->size[i] = sizes[i];
		offset += sizes[i];
	}

	b->nplanes = n;
	b->committed = true;

	return KD_VPSS_OK;
}

/** Import every plane of a buffer and work out its physical addresses. */
static int vpss_buf_import(struct vpss_buf *b)
{
	unsigned i;
	int ret;

	if (b->imported)
		return KD_VPSS_OK;

	for (i = 0; i < b->nplanes; i++) {
		uint64_t base;

		ret = vpss_device_import(b->fd[i], &base);
		if (ret != KD_VPSS_OK) {
			while (i--)
				vpss_device_release(b->fd[i]);
			return ret;
		}
		b->phys[i] = base + b->offset[i];
	}

	b->imported = true;

	return KD_VPSS_OK;
}

static void vpss_buf_unimport(struct vpss_buf *b)
{
	unsigned i;

	if (!b->imported)
		return;

	for (i = 0; i < b->nplanes; i++)
		vpss_device_release(b->fd[i]);

	b->imported = false;
}

static struct vpss_chn *vpss_chn_of(kd_vpss_grp *grp, unsigned chn)
{
	if (chn >= KD_VPSS_MAX_CHN || !grp->chn[chn].present)
		return NULL;

	return &grp->chn[chn];
}

/* ------------------------------------------------------------------ */
/* group lifecycle                                                     */
/* ------------------------------------------------------------------ */

void kd_vpss_grp_cfg_default(kd_vpss_grp_cfg *cfg)
{
	if (!cfg)
		return;

	memset(cfg, 0, sizeof(*cfg));
	cfg->format = KD_VPSS_FMT_NV12;
	cfg->buffer_count = 4;
}

void kd_vpss_chn_cfg_default(kd_vpss_chn_cfg *cfg)
{
	if (!cfg)
		return;

	memset(cfg, 0, sizeof(*cfg));
	cfg->type = KD_VPSS_CHN_SCALE;
	cfg->format = KD_VPSS_FMT_NV12;
	cfg->buffer_count = 3;
}

int kd_vpss_create_grp(kd_vpss_grp **out, const kd_vpss_grp_cfg *cfg)
{
	kd_vpss_grp *grp;
	unsigned i;
	int ret;

	if (!out || !cfg)
		return KD_VPSS_ERR_INVAL;

	if (!cfg->width || !cfg->height || !cfg->buffer_count) {
		VPSS_ERR("input frame must have a size and at least one slot");
		return KD_VPSS_ERR_INVAL;
	}

	if (!kd_vpss_fmt_can_be_input(cfg->format)) {
		VPSS_ERR("format %d cannot be read out of DDR, use NV12, NV16 or YUYV",
			 (int)cfg->format);
		return KD_VPSS_ERR_INVAL;
	}

	grp = calloc(1, sizeof(*grp));
	if (!grp)
		return KD_VPSS_ERR_NOMEM;

	grp->cfg = *cfg;
	grp->stride = cfg->stride ? cfg->stride :
				    kd_vpss_default_stride(cfg->format, cfg->width);
	if (grp->stride % DW200_STRIDE_ALIGN) {
		VPSS_ERR("input stride %u is not a multiple of %u", grp->stride,
			 DW200_STRIDE_ALIGN);
		ret = KD_VPSS_ERR_INVAL;
		goto err_free;
	}

	grp->in_count = cfg->buffer_count;
	grp->in_bufs = calloc(grp->in_count, sizeof(*grp->in_bufs));
	grp->in_refs = calloc(grp->in_count, sizeof(*grp->in_refs));
	grp->reclaim_list = calloc(grp->in_count, sizeof(*grp->reclaim_list));
	if (!grp->in_bufs || !grp->in_refs || !grp->reclaim_list) {
		ret = KD_VPSS_ERR_NOMEM;
		goto err_free;
	}

	for (i = 0; i < grp->in_count; i++)
		vpss_buf_init(&grp->in_bufs[i]);

	for (i = 0; i < DW200_MAX_CHN; i++)
		grp->path_chn[i] = -1;

	pthread_mutex_init(&grp->lock, NULL);

	ret = vpss_device_get();
	if (ret != KD_VPSS_OK)
		goto err_mutex;

	VPSS_INFO("group %ux%u created, %u input slots", cfg->width, cfg->height,
		  grp->in_count);

	*out = grp;

	return KD_VPSS_OK;

err_mutex:
	pthread_mutex_destroy(&grp->lock);
err_free:
	free(grp->reclaim_list);
	free(grp->in_refs);
	free(grp->in_bufs);
	free(grp);
	return ret;
}

int kd_vpss_commit_in(kd_vpss_grp *grp, unsigned index,
		      const kd_vpss_plane *planes, unsigned nplanes)
{
	int ret;

	if (!grp || !planes)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (grp->started) {
		ret = KD_VPSS_ERR_STATE;
	} else if (index >= grp->in_count) {
		VPSS_ERR("input index %u is out of range", index);
		ret = KD_VPSS_ERR_INVAL;
	} else {
		ret = vpss_buf_set_planes(&grp->in_bufs[index], grp->cfg.format,
					  grp->stride, grp->cfg.height, planes,
					  nplanes);
	}

	pthread_mutex_unlock(&grp->lock);

	return ret;
}

int kd_vpss_commit_in_single(kd_vpss_grp *grp, unsigned index, int dmabuf_fd)
{
	int ret;

	if (!grp)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (grp->started) {
		ret = KD_VPSS_ERR_STATE;
	} else if (index >= grp->in_count) {
		VPSS_ERR("input index %u is out of range", index);
		ret = KD_VPSS_ERR_INVAL;
	} else {
		ret = vpss_buf_set_single(&grp->in_bufs[index], grp->cfg.format,
					  grp->stride, grp->cfg.height,
					  dmabuf_fd);
	}

	pthread_mutex_unlock(&grp->lock);

	return ret;
}

/* ------------------------------------------------------------------ */
/* channels                                                            */
/* ------------------------------------------------------------------ */

static int vpss_chn_alloc_scale(kd_vpss_grp *grp, struct vpss_chn *c)
{
	unsigned i;

	c->count = c->cfg.buffer_count;
	c->bufs = calloc(c->count, sizeof(*c->bufs));
	c->free_list = calloc(c->count, sizeof(*c->free_list));
	c->ready_list = calloc(c->count, sizeof(*c->ready_list));
	c->pts = calloc(c->count, sizeof(*c->pts));
	if (!c->bufs || !c->free_list || !c->ready_list || !c->pts)
		return KD_VPSS_ERR_NOMEM;

	for (i = 0; i < c->count; i++)
		vpss_buf_init(&c->bufs[i]);

	(void)grp;

	return KD_VPSS_OK;
}

static int vpss_chn_alloc_pass(kd_vpss_grp *grp, struct vpss_chn *c)
{
	/* A pass-through channel hands out the group's own input frames, so its
	 * queue is only as deep as the input ring. */
	c->count = grp->in_count;
	c->ready_list = calloc(c->count, sizeof(*c->ready_list));
	c->pts = calloc(c->count, sizeof(*c->pts));
	if (!c->ready_list || !c->pts)
		return KD_VPSS_ERR_NOMEM;

	return KD_VPSS_OK;
}

static void vpss_chn_free(struct vpss_chn *c)
{
	unsigned i;

	if (c->bufs) {
		for (i = 0; i < c->count; i++)
			vpss_buf_unimport(&c->bufs[i]);
		free(c->bufs);
	}

	free(c->free_list);
	free(c->ready_list);
	free(c->pts);

	memset(c, 0, sizeof(*c));
}

int kd_vpss_add_chn(kd_vpss_grp *grp, unsigned chn, const kd_vpss_chn_cfg *cfg)
{
	struct vpss_chn *c;
	int ret;

	if (!grp || !cfg || chn >= KD_VPSS_MAX_CHN)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (grp->started) {
		VPSS_ERR("channels cannot be added to a running group");
		ret = KD_VPSS_ERR_STATE;
		goto out;
	}

	if (grp->chn[chn].present) {
		VPSS_ERR("channel %u already exists", chn);
		ret = KD_VPSS_ERR_INVAL;
		goto out;
	}

	c = &grp->chn[chn];
	memset(c, 0, sizeof(*c));
	c->cfg = *cfg;
	c->type = cfg->type;
	c->hw_path = -1;

	if (cfg->type == KD_VPSS_CHN_PASS) {
		ret = vpss_chn_alloc_pass(grp, c);
		if (ret != KD_VPSS_OK)
			goto err;

		c->present = true;
		VPSS_INFO("channel %u: pass-through", chn);
		goto out;
	}

	if (grp->nscale >= KD_VPSS_MAX_SCALE_CHN) {
		VPSS_ERR("the engine has only %d write paths",
			 KD_VPSS_MAX_SCALE_CHN);
		ret = KD_VPSS_ERR_INVAL;
		goto err;
	}

	if (!cfg->width || !cfg->height || !cfg->buffer_count) {
		VPSS_ERR("channel %u needs a size and at least one buffer", chn);
		ret = KD_VPSS_ERR_INVAL;
		goto err;
	}

	if (cfg->crop.right || cfg->crop.bottom) {
		if (cfg->crop.right >= grp->cfg.width ||
		    cfg->crop.bottom >= grp->cfg.height ||
		    cfg->crop.left > cfg->crop.right ||
		    cfg->crop.top > cfg->crop.bottom) {
			VPSS_ERR("channel %u crop %u,%u-%u,%u does not fit a %ux%u frame",
				 chn, cfg->crop.left, cfg->crop.top,
				 cfg->crop.right, cfg->crop.bottom,
				 grp->cfg.width, grp->cfg.height);
			ret = KD_VPSS_ERR_INVAL;
			goto err;
		}
	}

	c->stride = cfg->stride ? cfg->stride :
				  kd_vpss_default_stride(cfg->format, cfg->width);
	if (c->stride % DW200_STRIDE_ALIGN) {
		VPSS_ERR("channel %u stride %u is not a multiple of %u", chn,
			 c->stride, DW200_STRIDE_ALIGN);
		ret = KD_VPSS_ERR_INVAL;
		goto err;
	}

	ret = vpss_chn_alloc_scale(grp, c);
	if (ret != KD_VPSS_OK)
		goto err;

	c->hw_path = (int)grp->nscale;
	grp->path_chn[grp->nscale] = (int)chn;
	grp->nscale++;
	c->present = true;

	VPSS_INFO("channel %u: scale to %ux%u on path %d", chn, cfg->width,
		  cfg->height, c->hw_path);

	ret = KD_VPSS_OK;
	goto out;

err:
	vpss_chn_free(c);
out:
	pthread_mutex_unlock(&grp->lock);
	return ret;
}

int kd_vpss_commit_out(kd_vpss_grp *grp, unsigned chn, unsigned index,
		       const kd_vpss_plane *planes, unsigned nplanes)
{
	struct vpss_chn *c;
	int ret;

	if (!grp || !planes)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	c = vpss_chn_of(grp, chn);
	if (!c || c->type != KD_VPSS_CHN_SCALE) {
		VPSS_ERR("channel %u takes no output buffers", chn);
		ret = KD_VPSS_ERR_INVAL;
	} else if (grp->started) {
		ret = KD_VPSS_ERR_STATE;
	} else if (index >= c->count) {
		VPSS_ERR("channel %u index %u is out of range", chn, index);
		ret = KD_VPSS_ERR_INVAL;
	} else {
		ret = vpss_buf_set_planes(&c->bufs[index], c->cfg.format,
					  c->stride, c->cfg.height, planes,
					  nplanes);
	}

	pthread_mutex_unlock(&grp->lock);

	return ret;
}

int kd_vpss_commit_out_single(kd_vpss_grp *grp, unsigned chn, unsigned index,
			      int dmabuf_fd)
{
	struct vpss_chn *c;
	int ret;

	if (!grp)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	c = vpss_chn_of(grp, chn);
	if (!c || c->type != KD_VPSS_CHN_SCALE) {
		VPSS_ERR("channel %u takes no output buffers", chn);
		ret = KD_VPSS_ERR_INVAL;
	} else if (grp->started) {
		ret = KD_VPSS_ERR_STATE;
	} else if (index >= c->count) {
		VPSS_ERR("channel %u index %u is out of range", chn, index);
		ret = KD_VPSS_ERR_INVAL;
	} else {
		ret = vpss_buf_set_single(&c->bufs[index], c->cfg.format,
					  c->stride, c->cfg.height, dmabuf_fd);
	}

	pthread_mutex_unlock(&grp->lock);

	return ret;
}

/* ------------------------------------------------------------------ */
/* start                                                               */
/* ------------------------------------------------------------------ */

static void vpss_build_hw_cfg(kd_vpss_grp *grp)
{
	unsigned path;

	memset(&grp->hw_cfg, 0, sizeof(grp->hw_cfg));
	grp->hw_cfg.in_width = grp->cfg.width;
	grp->hw_cfg.in_height = grp->cfg.height;
	grp->hw_cfg.in_format = vpss_fmt_to_dw200(grp->cfg.format);
	grp->hw_cfg.in_stride = grp->stride;

	for (path = 0; path < DW200_MAX_CHN; path++) {
		struct dw200_chn *hw = &grp->hw_cfg.chn[path];
		struct vpss_chn *c;

		if (grp->path_chn[path] < 0)
			continue;

		c = &grp->chn[grp->path_chn[path]];
		hw->enable = 1;
		hw->crop.left = c->cfg.crop.left;
		hw->crop.top = c->cfg.crop.top;
		hw->crop.right = c->cfg.crop.right;
		hw->crop.bottom = c->cfg.crop.bottom;
		hw->width = c->cfg.width;
		hw->height = c->cfg.height;
		hw->format = vpss_fmt_to_dw200(c->cfg.format);
		hw->stride = c->stride;
	}
}

/** Put this group's configuration back into the engine if someone else's is
 *  sitting there. Call with the device lock held. */
static int vpss_claim_engine(kd_vpss_grp *grp)
{
	if (vpss_device_cfg_owner() == grp)
		return KD_VPSS_OK;

	if (ioctl(vpss_device_fd(), DW200_IOC_CONFIG, &grp->hw_cfg) < 0) {
		VPSS_ERR("configuring the engine failed: %s", strerror(errno));
		vpss_device_set_cfg_owner(NULL);
		return errno == ERANGE || errno == EINVAL ? KD_VPSS_ERR_INVAL :
							    KD_VPSS_ERR_IO;
	}

	vpss_device_set_cfg_owner(grp);

	return KD_VPSS_OK;
}

int kd_vpss_start(kd_vpss_grp *grp)
{
	unsigned i, chn;
	int ret;

	if (!grp)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (grp->started) {
		ret = KD_VPSS_ERR_STATE;
		goto out;
	}

	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++)
		if (grp->chn[chn].present)
			break;
	if (chn == KD_VPSS_MAX_CHN) {
		VPSS_ERR("the group has no channels");
		ret = KD_VPSS_ERR_STATE;
		goto out;
	}

	for (i = 0; i < grp->in_count; i++) {
		if (!grp->in_bufs[i].committed) {
			VPSS_ERR("input slot %u was never committed", i);
			ret = KD_VPSS_ERR_STATE;
			goto out;
		}
	}

	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++) {
		struct vpss_chn *c = &grp->chn[chn];

		if (!c->present || c->type != KD_VPSS_CHN_SCALE)
			continue;

		for (i = 0; i < c->count; i++) {
			if (!c->bufs[i].committed) {
				VPSS_ERR("channel %u slot %u was never committed",
					 chn, i);
				ret = KD_VPSS_ERR_STATE;
				goto out;
			}
		}
	}

	vpss_build_hw_cfg(grp);

	vpss_device_lock();

	for (i = 0; i < grp->in_count; i++) {
		ret = vpss_buf_import(&grp->in_bufs[i]);
		if (ret != KD_VPSS_OK) {
			VPSS_ERR("importing input slot %u failed", i);
			goto out_unlock;
		}
	}

	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++) {
		struct vpss_chn *c = &grp->chn[chn];

		if (!c->present || c->type != KD_VPSS_CHN_SCALE)
			continue;

		for (i = 0; i < c->count; i++) {
			ret = vpss_buf_import(&c->bufs[i]);
			if (ret != KD_VPSS_OK) {
				VPSS_ERR("importing channel %u slot %u failed",
					 chn, i);
				goto out_unlock;
			}
		}
	}

	/* Program the engine now rather than on the first frame so that a bad
	 * geometry is reported by start() and not by put_frame(). */
	ret = vpss_claim_engine(grp);
	if (ret != KD_VPSS_OK)
		goto out_unlock;

	vpss_device_unlock();

	/* Every output buffer starts out free, every input slot unreferenced. */
	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++) {
		struct vpss_chn *c = &grp->chn[chn];

		if (!c->present)
			continue;

		c->nready = 0;
		c->dropped = 0;
		if (c->type != KD_VPSS_CHN_SCALE)
			continue;

		c->nfree = c->count;
		for (i = 0; i < c->count; i++)
			c->free_list[i] = i;
	}

	memset(grp->in_refs, 0, grp->in_count * sizeof(*grp->in_refs));
	grp->nreclaim = 0;
	grp->started = true;

	VPSS_INFO("group started, %u scale channels", grp->nscale);

	ret = KD_VPSS_OK;
	goto out;

out_unlock:
	vpss_device_unlock();
out:
	pthread_mutex_unlock(&grp->lock);
	return ret;
}

/* ------------------------------------------------------------------ */
/* running                                                             */
/* ------------------------------------------------------------------ */

/** Queue an input index for return upstream. Call with the group locked. */
static void vpss_push_reclaim(kd_vpss_grp *grp, unsigned index)
{
	if (grp->nreclaim < grp->in_count)
		grp->reclaim_list[grp->nreclaim++] = index;
}

/** Run one frame through the engine. Call with the group locked. */
static int vpss_run_frame(kd_vpss_grp *grp, unsigned in_index,
			  const int *slot, unsigned *done_mask)
{
	struct vpss_buf *in = &grp->in_bufs[in_index];
	struct dw200_frame frame;
	struct dw200_wait wait;
	unsigned path;
	int ret;

	memset(&frame, 0, sizeof(frame));
	frame.in_y = in->phys[0];
	if (in->nplanes > 1)
		frame.in_cb = in->phys[1];
	if (in->nplanes > 2)
		frame.in_cr = in->phys[2];

	for (path = 0; path < DW200_MAX_CHN; path++) {
		struct vpss_chn *c;
		struct vpss_buf *out;

		if (slot[path] < 0)
			continue;

		c = &grp->chn[grp->path_chn[path]];
		out = &c->bufs[slot[path]];

		frame.out_y[path] = out->phys[0];
		if (out->nplanes > 1)
			frame.out_cb[path] = out->phys[1];
		if (out->nplanes > 2)
			frame.out_cr[path] = out->phys[2];
	}

	vpss_device_lock();

	ret = vpss_claim_engine(grp);
	if (ret != KD_VPSS_OK)
		goto out;

	if (ioctl(vpss_device_fd(), DW200_IOC_START_FRAME, &frame) < 0) {
		VPSS_ERR("starting a frame failed: %s", strerror(errno));
		ret = KD_VPSS_ERR_IO;
		goto out;
	}

	memset(&wait, 0, sizeof(wait));
	wait.timeout_ms = VPSS_FRAME_TIMEOUT_MS;
	if (ioctl(vpss_device_fd(), DW200_IOC_WAIT_FRAME, &wait) < 0) {
		VPSS_ERR("waiting for a frame failed: %s", strerror(errno));
		ret = KD_VPSS_ERR_IO;
		goto out;
	}

	if (wait.error_mask) {
		/* The driver has already reset the engine, which dropped the
		 * static configuration with it. */
		VPSS_ERR("the engine reported 0x%x, done 0x%x", wait.error_mask,
			 wait.done_mask);
		vpss_device_set_cfg_owner(NULL);
		ret = KD_VPSS_ERR_IO;
		goto out;
	}

	*done_mask = wait.done_mask;
	ret = KD_VPSS_OK;

out:
	vpss_device_unlock();
	return ret;
}

int kd_vpss_put_frame(kd_vpss_grp *grp, unsigned in_index, int64_t pts,
		      unsigned *chn_mask)
{
	int slot[DW200_MAX_CHN];
	unsigned done_mask = 0;
	unsigned produced = 0;
	unsigned nsubmit = 0;
	unsigned refs = 0;
	unsigned path, chn;
	int ret;

	if (!grp)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (!grp->started) {
		ret = KD_VPSS_ERR_STATE;
		goto out;
	}

	if (in_index >= grp->in_count) {
		VPSS_ERR("input index %u is out of range", in_index);
		ret = KD_VPSS_ERR_INVAL;
		goto out;
	}

	/* Take one free output buffer per scale channel. A channel with none
	 * left sits this frame out instead of stalling the group. */
	for (path = 0; path < DW200_MAX_CHN; path++) {
		struct vpss_chn *c;

		slot[path] = -1;
		if (grp->path_chn[path] < 0)
			continue;

		c = &grp->chn[grp->path_chn[path]];
		if (c->nfree) {
			slot[path] = (int)c->free_list[--c->nfree];
			nsubmit++;
		} else {
			c->dropped++;
		}
	}

	/* Pass-through channels always have room unless the application has
	 * stopped reclaiming altogether. */
	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++) {
		struct vpss_chn *c = &grp->chn[chn];

		if (!c->present || c->type != KD_VPSS_CHN_PASS)
			continue;

		if (c->nready < c->count)
			refs++;
		else
			c->dropped++;
	}

	if (!nsubmit && !refs) {
		ret = KD_VPSS_ERR_AGAIN;
		goto out;
	}

	if (nsubmit) {
		ret = vpss_run_frame(grp, in_index, slot, &done_mask);
		if (ret != KD_VPSS_OK) {
			/* The frame never happened: give the output buffers
			 * back and leave the input frame alone. */
			for (path = 0; path < DW200_MAX_CHN; path++) {
				struct vpss_chn *c;

				if (slot[path] < 0)
					continue;
				c = &grp->chn[grp->path_chn[path]];
				c->free_list[c->nfree++] = (unsigned)slot[path];
			}
			goto out;
		}
	}

	/* Hand the finished buffers to their consumers. */
	for (path = 0; path < DW200_MAX_CHN; path++) {
		struct vpss_chn *c;

		if (slot[path] < 0)
			continue;

		c = &grp->chn[grp->path_chn[path]];

		if (!(done_mask & (1u << path))) {
			VPSS_WARN("path %u did not finish, dropping the frame",
				  path);
			c->free_list[c->nfree++] = (unsigned)slot[path];
			c->dropped++;
			continue;
		}

		c->pts[slot[path]] = pts;
		c->ready_list[c->nready++] = (unsigned)slot[path];
		produced |= 1u << grp->path_chn[path];
	}

	/* Pass-through channels get a reference to the input frame itself,
	 * which is what keeps it from going back upstream. */
	refs = 0;
	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++) {
		struct vpss_chn *c = &grp->chn[chn];

		if (!c->present || c->type != KD_VPSS_CHN_PASS)
			continue;
		if (c->nready >= c->count)
			continue;

		c->pts[in_index] = pts;
		c->ready_list[c->nready++] = in_index;
		produced |= 1u << chn;
		refs++;
	}

	grp->in_refs[in_index] = refs;
	if (!refs)
		vpss_push_reclaim(grp, in_index);

	if (chn_mask)
		*chn_mask = produced;

	ret = KD_VPSS_OK;

out:
	pthread_mutex_unlock(&grp->lock);
	return ret;
}

int kd_vpss_reclaim_frame(kd_vpss_grp *grp, unsigned *in_index)
{
	int ret;

	if (!grp || !in_index)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (!grp->nreclaim) {
		ret = KD_VPSS_ERR_AGAIN;
	} else {
		*in_index = grp->reclaim_list[0];
		memmove(&grp->reclaim_list[0], &grp->reclaim_list[1],
			(--grp->nreclaim) * sizeof(*grp->reclaim_list));
		ret = KD_VPSS_OK;
	}

	pthread_mutex_unlock(&grp->lock);

	return ret;
}

int kd_vpss_get_chn_frame(kd_vpss_grp *grp, unsigned chn, kd_vpss_frame *f)
{
	struct vpss_buf *b;
	struct vpss_chn *c;
	unsigned index, i;
	int ret;

	if (!grp || !f)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	c = vpss_chn_of(grp, chn);
	if (!c) {
		ret = KD_VPSS_ERR_INVAL;
		goto out;
	}

	if (!c->nready) {
		ret = KD_VPSS_ERR_AGAIN;
		goto out;
	}

	index = c->ready_list[0];
	memmove(&c->ready_list[0], &c->ready_list[1],
		(--c->nready) * sizeof(*c->ready_list));

	memset(f, 0, sizeof(*f));
	f->index = index;
	f->pts = c->pts[index];
	f->_chn = chn;

	if (c->type == KD_VPSS_CHN_SCALE) {
		b = &c->bufs[index];
		f->width = c->cfg.width;
		f->height = c->cfg.height;
		f->stride = c->stride;
		f->format = c->cfg.format;
	} else {
		b = &grp->in_bufs[index];
		f->width = grp->cfg.width;
		f->height = grp->cfg.height;
		f->stride = grp->stride;
		f->format = grp->cfg.format;
	}

	f->nplanes = b->nplanes;
	for (i = 0; i < b->nplanes; i++) {
		f->fd[i] = b->fd[i];
		f->offset[i] = b->offset[i];
		f->size[i] = b->size[i];
		f->phys[i] = b->phys[i];
	}

	ret = KD_VPSS_OK;

out:
	pthread_mutex_unlock(&grp->lock);
	return ret;
}

int kd_vpss_release_chn_frame(kd_vpss_grp *grp, unsigned chn,
			      const kd_vpss_frame *f)
{
	struct vpss_chn *c;
	int ret;

	if (!grp || !f)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	c = vpss_chn_of(grp, chn);
	if (!c || f->_chn != chn || f->index >= c->count) {
		VPSS_ERR("frame does not belong to channel %u", chn);
		ret = KD_VPSS_ERR_INVAL;
		goto out;
	}

	if (c->type == KD_VPSS_CHN_SCALE) {
		if (c->nfree >= c->count) {
			VPSS_ERR("channel %u slot %u released twice", chn,
				 f->index);
			ret = KD_VPSS_ERR_INVAL;
			goto out;
		}
		c->free_list[c->nfree++] = f->index;
	} else if (grp->in_refs[f->index]) {
		/* The last pass-through reference lets the input frame go back
		 * upstream. */
		if (--grp->in_refs[f->index] == 0)
			vpss_push_reclaim(grp, f->index);
	}

	ret = KD_VPSS_OK;

out:
	pthread_mutex_unlock(&grp->lock);
	return ret;
}

unsigned kd_vpss_chn_dropped(const kd_vpss_grp *grp, unsigned chn)
{
	if (!grp || chn >= KD_VPSS_MAX_CHN || !grp->chn[chn].present)
		return 0;

	return grp->chn[chn].dropped;
}

/* ------------------------------------------------------------------ */
/* teardown                                                            */
/* ------------------------------------------------------------------ */

int kd_vpss_stop(kd_vpss_grp *grp)
{
	unsigned chn, i;

	if (!grp)
		return KD_VPSS_ERR_INVAL;

	pthread_mutex_lock(&grp->lock);

	if (!grp->started) {
		pthread_mutex_unlock(&grp->lock);
		return KD_VPSS_OK;
	}

	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++) {
		struct vpss_chn *c = &grp->chn[chn];

		if (!c->present)
			continue;

		c->nready = 0;
		if (c->type != KD_VPSS_CHN_SCALE)
			continue;

		c->nfree = c->count;
		for (i = 0; i < c->count; i++)
			c->free_list[i] = i;
	}

	memset(grp->in_refs, 0, grp->in_count * sizeof(*grp->in_refs));
	grp->nreclaim = 0;
	grp->started = false;

	pthread_mutex_unlock(&grp->lock);

	VPSS_INFO("group stopped");

	return KD_VPSS_OK;
}

void kd_vpss_destroy_grp(kd_vpss_grp *grp)
{
	unsigned chn, i;

	if (!grp)
		return;

	kd_vpss_stop(grp);

	pthread_mutex_lock(&grp->lock);

	vpss_device_lock();

	if (vpss_device_cfg_owner() == grp)
		vpss_device_set_cfg_owner(NULL);

	for (chn = 0; chn < KD_VPSS_MAX_CHN; chn++)
		if (grp->chn[chn].present)
			vpss_chn_free(&grp->chn[chn]);

	for (i = 0; i < grp->in_count; i++)
		vpss_buf_unimport(&grp->in_bufs[i]);

	vpss_device_unlock();

	pthread_mutex_unlock(&grp->lock);
	pthread_mutex_destroy(&grp->lock);

	free(grp->reclaim_list);
	free(grp->in_refs);
	free(grp->in_bufs);
	free(grp);

	vpss_device_put();
}
