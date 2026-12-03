/*
 * libvcodec - decoder
 *
 *   the OUTPUT queue  = bitstream going in
 *   the CAPTURE queue = frames coming out
 *
 * Mirror image of the encoder: the frame side is multi-planar and the
 * bitstream side single-planar, because the driver derives the plane count
 * from the pixel format. See the header of kd_enc.c.
 *
 * Starting up
 * -----------
 * The frame queue is brought up once, with the buffers that will carry the
 * whole stream, and is not taken down again unless the stream itself changes
 * shape. That is possible because the driver answers G_FMT on the frame queue
 * from session state alone (mvx_session.c:2425-2445): with a resolution hint
 * from the container or the SDP, and a downscale target, the final geometry is
 * known before the firmware is even fetched. kd_dec_create() therefore leaves
 * the device fully described, and an application can size its DRM buffers and
 * attach them before kd_dec_start() ever runs.
 *
 * When the geometry cannot be predicted the application may skip that and wait
 * for KD_ERR_SRC_CHANGE instead; dec_probe_output() below brings the queue up
 * with a placeholder in the meantime. Either way a group that stops serving
 * the stream is reported the same way, and dec_stop_output_queue() is what
 * makes replacing it safe.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define _GNU_SOURCE

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "kd_common.h"
#include "kd_mvx.h"

#define KD_DEC_IN_TYPE V4L2_BUF_TYPE_VIDEO_OUTPUT /* bitstream */
#define KD_DEC_OUT_TYPE V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE /* frames */

#define KD_DEC_DEFAULT_STREAM_BUFS 4
#define KD_DEC_DEFAULT_STREAM_SIZE (1024 * 1024)

/*
 * Geometry used to bring the frame queue up before the real resolution is
 * known, see dec_probe_output(). Only has to be non-zero and plausible; small
 * keeps the throwaway allocation cheap.
 */
#define KD_DEC_PROBE_WIDTH 320
#define KD_DEC_PROBE_HEIGHT 240

/* How long to wait for the firmware to hand its frames back before taking the
 * queue down anyway, see dec_stop_output_queue() */
#define KD_DEC_SWAP_TIMEOUT_MS 200

/*
 * Floor under the buffer count reported by kd_dec_get_frameinfo().
 *
 * V4L2_CID_MIN_BUFFERS_FOR_CAPTURE reads mvx_session's port[OUTPUT].buffer_min,
 * which is 1 until the firmware reports the sequence header. That report does
 * not raise a V4L2 event of any kind - SOURCE_CHANGE comes from the earlier
 * allocation message, tens of milliseconds ahead of it - so a count read before
 * or at SOURCE_CHANGE cannot be trusted and there is nothing to wait for.
 *
 * Hence a floor: enough that the usual stream is served without a second round,
 * and when it is not, the firmware hands the buffers back flagged and
 * kd_dec_get_frame() asks for a bigger group.
 */
#define KD_DEC_MIN_BUFFERS_FLOOR 4

struct kd_dec {
	int fd;
	kd_dec_cfg cfg;

	kd_bufgroup *in; /* bitstream, internal */
	kd_bufgroup *out; /* frames, supplied by the application */
	bool out_owned; /* out was allocated by us, not by the application */

	bool started;
	bool out_attached; /* out is bound to the queue, streaming or not */
	bool out_streaming;
	bool probing; /* out is the throwaway group from dec_probe_output() */
	bool draining;
	bool got_last;

	bool info_valid;
	kd_dec_frameinfo info;
};

/* ========================================================================
 * Formats and events
 * ======================================================================== */

static int dec_subscribe(struct kd_dec *dec, uint32_t type)
{
	struct v4l2_event_subscription sub;

	memset(&sub, 0, sizeof(sub));
	sub.type = type;

	if (kd_ioctl(dec->fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) {
		KD_LOGE("subscribing to event %u failed: %s", type,
			strerror(errno));
		return kd_errno_to_err(errno);
	}

	return KD_OK;
}

/**
 * Describe the bitstream.
 *
 * In this driver the coded size decides the frame size: the tail of
 * mvx_session_set_format() re-derives the frame port from the coded one. So
 * the width and height given here are what the frame queue reports until the
 * firmware has parsed the stream, which is what lets the output buffers be
 * sized and attached before starting. Fill cfg.width/height in whenever the
 * application knows them.
 *
 * Zero is not passed on to the driver though. try_format() has no lower
 * bound, so 0x0 would make the frame buffers come out 0 bytes long and
 * nothing could be allocated from the reported geometry.
 */
static int dec_set_coded_format(struct kd_dec *dec)
{
	const kd_dec_cfg *cfg = &dec->cfg;
	struct v4l2_format f;

	memset(&f, 0, sizeof(f));
	f.type = KD_DEC_IN_TYPE;
	f.fmt.pix.width = cfg->width != 0 ? cfg->width : KD_DEC_PROBE_WIDTH;
	f.fmt.pix.height = cfg->height != 0 ? cfg->height : KD_DEC_PROBE_HEIGHT;
	f.fmt.pix.pixelformat = kd_codec_fourcc(cfg->codec);
	f.fmt.pix.field = V4L2_FIELD_NONE;
	f.fmt.pix.sizeimage = (uint32_t)cfg->stream_buffer_size;

	if (kd_ioctl(dec->fd, VIDIOC_S_FMT, &f) < 0) {
		KD_LOGE("setting the coded format failed (fourcc=0x%08x): %s",
			kd_codec_fourcc(cfg->codec), strerror(errno));
		return kd_errno_to_err(errno);
	}

	if (f.fmt.pix.sizeimage > dec->cfg.stream_buffer_size)
		dec->cfg.stream_buffer_size = f.fmt.pix.sizeimage;

	return KD_OK;
}

/**
 * Pick the pixel format of the frames.
 *
 * Width and height are overridden by the driver from the coded side, so this
 * really only selects a fourcc - but it has to be issued after the downscale
 * is set, because S_FMT is the only thing that re-runs try_format() and so the
 * only thing that folds the downscale into the geometry G_FMT reports. The
 * frame side is multi-planar, see the file header.
 */
static int dec_set_frame_format(struct kd_dec *dec)
{
	const kd_dec_cfg *cfg = &dec->cfg;
	struct v4l2_format f;

	memset(&f, 0, sizeof(f));
	f.type = KD_DEC_OUT_TYPE;
	f.fmt.pix_mp.width = cfg->width != 0 ? cfg->width : KD_DEC_PROBE_WIDTH;
	f.fmt.pix_mp.height = cfg->height != 0 ? cfg->height :
						 KD_DEC_PROBE_HEIGHT;
	f.fmt.pix_mp.pixelformat = kd_pixfmt_fourcc(cfg->pixfmt);
	f.fmt.pix_mp.field = V4L2_FIELD_NONE;
	f.fmt.pix_mp.num_planes = 1;

	if (kd_ioctl(dec->fd, VIDIOC_S_FMT, &f) < 0) {
		KD_LOGE("setting the output frame format failed "
			"(fourcc=0x%08x): %s",
			kd_pixfmt_fourcc(cfg->pixfmt), strerror(errno));
		return kd_errno_to_err(errno);
	}

	return KD_OK;
}

/**
 * Ask the firmware to scale the frames down on their way out.
 *
 * Goes between the two S_FMTs above. Setting it only records the size in the
 * session; the frame port is not touched until the next try_format() - either
 * the S_FMT that follows this call, or the one the driver runs itself once the
 * firmware reports the sequence geometry. Skip the first and G_FMT keeps
 * answering with the full coded size while the decoder produces scaled frames.
 *
 * It also has to happen before either queue starts streaming, because that is
 * when the firmware is loaded and the driver stops accepting the option. See
 * kd_mvx.h.
 */
static int dec_set_downscale(struct kd_dec *dec)
{
	struct kd_mvx_dsl_frame dsl;

	if (dec->cfg.scale_width == 0 || dec->cfg.scale_height == 0)
		return KD_OK;

	memset(&dsl, 0, sizeof(dsl));
	dsl.width = dec->cfg.scale_width;
	dsl.height = dec->cfg.scale_height;

	if (kd_ioctl(dec->fd, KD_VIDIOC_S_MVX_DSL_FRAME, &dsl) < 0) {
		KD_LOGE("asking the decoder to scale down to %ux%u failed: %s",
			dsl.width, dsl.height, strerror(errno));
		return kd_errno_to_err(errno);
	}

	KD_LOGI("decoder will scale its output down to %ux%u", dsl.width,
		dsl.height);

	return KD_OK;
}

static int dec_refresh_frameinfo(struct kd_dec *dec)
{
	struct v4l2_format f;
	struct v4l2_control ctrl;

	memset(&f, 0, sizeof(f));
	f.type = KD_DEC_OUT_TYPE;

	if (kd_ioctl(dec->fd, VIDIOC_G_FMT, &f) < 0) {
		KD_LOGE("reading back the output frame format failed: %s",
			strerror(errno));
		return kd_errno_to_err(errno);
	}

	dec->info.width = f.fmt.pix_mp.width;
	dec->info.height = f.fmt.pix_mp.height;
	dec->info.stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;

	dec->info.buffer_size = 0;
	{
		unsigned p;

		dec->info.nplanes = f.fmt.pix_mp.num_planes;
		if (dec->info.nplanes > KD_FRAME_MAX_PLANES)
			dec->info.nplanes = KD_FRAME_MAX_PLANES;

		memset(dec->info.plane_size, 0, sizeof(dec->info.plane_size));
		memset(dec->info.plane_stride, 0,
		       sizeof(dec->info.plane_stride));

		for (p = 0; p < dec->info.nplanes; p++) {
			dec->info.plane_size[p] =
				f.fmt.pix_mp.plane_fmt[p].sizeimage;
			dec->info.plane_stride[p] =
				f.fmt.pix_mp.plane_fmt[p].bytesperline;
			dec->info.buffer_size += dec->info.plane_size[p];
		}
	}

	if (kd_fourcc_pixfmt(f.fmt.pix_mp.pixelformat, &dec->info.pixfmt) !=
	    KD_OK)
		dec->info.pixfmt = dec->cfg.pixfmt;

	if (dec->info.stride == 0)
		dec->info.stride =
			kd_default_stride(dec->info.pixfmt, dec->info.width);

	if (dec->info.buffer_size == 0)
		dec->info.buffer_size = kd_frame_size(
			dec->info.pixfmt, dec->info.stride, dec->info.height);

	/*
	 * A driver that answered G_FMT but left the plane sizes at zero would
	 * leave the application nothing to allocate from. Fall back to one
	 * plane holding the whole frame, which is at least self-consistent,
	 * and let attaching complain if the queue really wanted more.
	 */
	if (dec->info.nplanes == 0 || dec->info.plane_size[0] == 0) {
		dec->info.nplanes = 1;
		dec->info.plane_size[0] = dec->info.buffer_size;
		dec->info.plane_stride[0] = dec->info.stride;
	}

	/* Smallest number of output buffers the driver will work with, never
	 * below the floor - see KD_DEC_MIN_BUFFERS_FLOOR */
	memset(&ctrl, 0, sizeof(ctrl));
	ctrl.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
	dec->info.min_buffers = kd_ioctl(dec->fd, VIDIOC_G_CTRL, &ctrl) == 0 ?
					(unsigned)ctrl.value :
					0;

	if (dec->info.min_buffers < KD_DEC_MIN_BUFFERS_FLOOR)
		dec->info.min_buffers = KD_DEC_MIN_BUFFERS_FLOOR;

	dec->info_valid = true;

	KD_LOGI("decoder output: %ux%u stride=%u %zu bytes per frame, "
		"at least %u buffers needed",
		dec->info.width, dec->info.height, dec->info.stride,
		dec->info.buffer_size, dec->info.min_buffers);

	return KD_OK;
}

/**
 * Does the attached group still serve the geometry in dec->info?
 *
 * The firmware raises SOURCE_CHANGE as soon as it has parsed the sequence
 * header, whether or not anything actually moved. When the buffers were sized
 * from the hint and the hint was right - the normal case - they already fit,
 * and the event is nothing for the caller to act on.
 */
static bool dec_output_still_fits(const struct kd_dec *dec)
{
	unsigned p;

	if (dec->out == NULL || !dec->out_attached || dec->probing)
		return false;

	if (dec->out->count < dec->info.min_buffers)
		return false;

	if (dec->out->nplanes != dec->info.nplanes)
		return false;

	/* plane_size is what the queue reported when the group was attached,
	 * which is what the buffers were allocated for */
	for (p = 0; p < dec->info.nplanes; p++)
		if (dec->out->plane_size[p] < dec->info.plane_size[p])
			return false;

	return true;
}

/**
 * Drain the event queue.
 * Returns KD_ERR_SRC_CHANGE when the output buffers no longer serve the stream
 * (frameinfo has already been refreshed), KD_OK when there is nothing to
 * report.
 */
static int dec_drain_events(struct kd_dec *dec)
{
	int result = KD_OK;

	for (;;) {
		struct v4l2_event ev;

		memset(&ev, 0, sizeof(ev));

		if (kd_ioctl(dec->fd, VIDIOC_DQEVENT, &ev) < 0) {
			if (errno != ENOENT)
				KD_LOGW("DQEVENT failed: %s", strerror(errno));
			break;
		}

		switch (ev.type) {
		case V4L2_EVENT_SOURCE_CHANGE:
			dec_refresh_frameinfo(dec);

			if (dec_output_still_fits(dec)) {
				KD_LOGI("SOURCE_CHANGE: %ux%u, the frames "
					"already attached fit it",
					dec->info.width, dec->info.height);
				break;
			}

			KD_LOGI("SOURCE_CHANGE: %ux%u, the output buffers have "
				"to be replaced",
				dec->info.width, dec->info.height);
			result = KD_ERR_SRC_CHANGE;
			break;
		case V4L2_EVENT_EOS:
			KD_LOGI("EOS event received");
			break;
		default:
			break;
		}
	}

	return result;
}

/* ========================================================================
 * Create and destroy
 * ======================================================================== */

void kd_dec_cfg_default(kd_dec_cfg *cfg)
{
	if (cfg == NULL)
		return;

	memset(cfg, 0, sizeof(*cfg));
	cfg->codec = KD_CODEC_H264;
	cfg->pixfmt = KD_PIXFMT_NV12;
	cfg->stream_buffers = KD_DEC_DEFAULT_STREAM_BUFS;
	cfg->stream_buffer_size = KD_DEC_DEFAULT_STREAM_SIZE;
}

/*
 * Everything that has to be settled before the firmware is loaded happens
 * here rather than in kd_dec_start(), so that between create and start the
 * device is fully described: G_FMT answers with the geometry the frames will
 * have, which is what kd_dec_get_frameinfo() and kd_dec_attach_output() need
 * in order to be callable that early.
 */
int kd_dec_create(kd_dec **out, const kd_dec_cfg *cfg)
{
	struct kd_dec *dec;
	int fd;
	int ret;

	if (out == NULL || cfg == NULL)
		return KD_ERR_INVAL;

	if (kd_codec_fourcc(cfg->codec) == 0 ||
	    kd_pixfmt_fourcc(cfg->pixfmt) == 0) {
		KD_LOGE("unknown codec or pixel format");
		return KD_ERR_INVAL;
	}

	fd = kd_open_device(cfg->dev);
	if (fd < 0)
		return fd;

	dec = calloc(1, sizeof(*dec));
	if (dec == NULL) {
		close(fd);
		return KD_ERR_NOMEM;
	}

	dec->fd = fd;
	dec->cfg = *cfg;

	if (dec->cfg.stream_buffers == 0)
		dec->cfg.stream_buffers = KD_DEC_DEFAULT_STREAM_BUFS;

	if (dec->cfg.stream_buffer_size == 0)
		dec->cfg.stream_buffer_size = KD_DEC_DEFAULT_STREAM_SIZE;

	ret = dec_set_coded_format(dec);
	if (ret != KD_OK)
		goto fail;

	ret = dec_set_downscale(dec);
	if (ret != KD_OK)
		goto fail;

	ret = dec_set_frame_format(dec);
	if (ret != KD_OK)
		goto fail;

	/* Subscribing has to happen before STREAMON or the first
	 * SOURCE_CHANGE is lost */
	ret = dec_subscribe(dec, V4L2_EVENT_SOURCE_CHANGE);
	if (ret != KD_OK)
		goto fail;

	dec_subscribe(dec, V4L2_EVENT_EOS);

	ret = dec_refresh_frameinfo(dec);
	if (ret != KD_OK)
		goto fail;

	*out = dec;

	return KD_OK;

fail:
	close(fd);
	free(dec);

	return ret;
}

/**
 * Take the frame queue down so the buffers on it can be replaced.
 *
 * Every frame the firmware still holds is collected first. That is not
 * politeness, it is what keeps the swap safe: mvx_session_streamoff() only
 * skips sending STATE_STOPPED + FLUSH to the firmware once one of
 * port->flushed / is_flushing / isreallocting is set, and all three are clear
 * in the stretch between the firmware announcing the geometry and the driver
 * flushing the queue of its own accord. A STREAMOFF landing in there reaches a
 * firmware still in sequence setup, which aborts the session for good. The
 * buffers come back as part of that same flush, so waiting for them puts the
 * STREAMOFF after it rather than inside it.
 */
static void dec_stop_output_queue(struct kd_dec *dec)
{
	unsigned outstanding = 0;
	unsigned rounds;
	unsigned i;

	if (!dec->out_streaming)
		return;

	for (i = 0; i < dec->out->count; i++)
		if (dec->out->slots[i].queued)
			outstanding++;

	/*
	 * Bounded on purpose. A queue the driver has given up on answers POLLIN
	 * and then refuses the DQBUF behind it, which would keep this spinning
	 * for good - and it runs on the teardown path, where the worst outcome
	 * has to be a frame left behind, not a process that will not exit.
	 */
	rounds = 2 * dec->out->count + 4;

	while (outstanding > 0 && rounds-- > 0) {
		struct kd_dqinfo info;
		short revents = 0;
		int ret = kd_bufgroup_dqbuf(dec->out, &info);

		if (ret == KD_OK) {
			outstanding--;
			continue;
		}

		if (ret != KD_ERR_AGAIN) {
			KD_LOGW("the frame queue stopped answering with %u "
				"frame(s) still out: %s",
				outstanding, kd_strerror(ret));
			break;
		}

		if (kd_poll(dec->fd, POLLIN, KD_DEC_SWAP_TIMEOUT_MS,
			    &revents) != KD_OK ||
		    (revents & POLLIN) == 0) {
			KD_LOGW("the decoder did not hand %u frame(s) back "
				"within %d ms, stopping the queue anyway",
				outstanding, KD_DEC_SWAP_TIMEOUT_MS);
			break;
		}
	}

	kd_streamoff(dec->fd, KD_DEC_OUT_TYPE);
	kd_bufgroup_reset_queued(dec->out);
	dec->out_streaming = false;
}

/** Let go of the group currently on the frame queue. The queue must be
 *  stopped; see dec_stop_output_queue(). */
static void dec_unbind_output(struct kd_dec *dec)
{
	if (dec->out == NULL)
		return;

	if (dec->out_attached)
		kd_bufgroup_detach(dec->out);

	if (dec->out_owned)
		kd_bufgroup_destroy(dec->out);

	dec->out = NULL;
	dec->out_owned = false;
	dec->out_attached = false;
	dec->probing = false;
}

/** REQBUFS the group onto the frame queue and hand every buffer to the driver.
 *  Takes ownership of @grp on success when @owned. */
static int dec_bind_output(struct kd_dec *dec, kd_bufgroup *grp, bool owned)
{
	int ret;

	ret = kd_bufgroup_attach(grp, dec->fd, KD_DEC_OUT_TYPE,
				 dec->info.buffer_size);
	if (ret != KD_OK) {
		KD_LOGE("attaching the output buffers failed: %s",
			kd_strerror(ret));
		return ret;
	}

	/*
	 * Queuing before STREAMON is fine: until the firmware is loaded the
	 * driver parks the buffers on a pending list and replays both
	 * directions from mvx_session.c:2325-2330 as soon as it is.
	 */
	ret = kd_bufgroup_queue_all(grp);
	if (ret != KD_OK) {
		kd_bufgroup_detach(grp);
		return ret;
	}

	dec->out = grp;
	dec->out_owned = owned;
	dec->out_attached = true;

	return KD_OK;
}

/**
 * Build the group to start with when the application attached none.
 *
 * The firmware is only fetched once BOTH queues are streaming: see
 * mvx_session_streamon() in mvx_session.c, which does
 *
 *	if (!is_stream_on(session))
 *		return 0;
 *
 * and only reaches mvx_fw_cache_get() below that. So streaming the bitstream
 * queue alone parses nothing: no SOURCE_CHANGE is ever raised, no bitstream
 * buffer ever comes back, and the application waits forever.
 *
 * With cfg.auto_output_buffers set the library owns the frames anyway and can
 * simply allocate them now. Without it the application intends to supply the
 * frames once it hears the geometry, so a single placeholder goes on the queue
 * to get past the gate; the firmware never fills it, because it announces the
 * geometry (MVX_FW_CODE_ALLOC_PARAM in handle_fw_message()) before producing a
 * frame, and kd_dec_attach_output() replaces the group at that point.
 */
static int dec_probe_output(struct kd_dec *dec)
{
	kd_bufgroup *grp = NULL;
	unsigned count = dec->cfg.auto_output_buffers;
	bool placeholder = count == 0;
	int ret;

	if (placeholder)
		count = 1;
	else if (count < dec->info.min_buffers)
		count = dec->info.min_buffers;

	ret = kd_bufgroup_create_internal(&grp, count);
	if (ret != KD_OK)
		return ret;

	ret = dec_bind_output(dec, grp, true);
	if (ret != KD_OK) {
		kd_bufgroup_destroy(grp);
		return ret;
	}

	if (placeholder) {
		dec->probing = true;
		KD_LOGI("no output frames attached, starting with one "
			"placeholder and waiting for the firmware to report "
			"the resolution");
	} else {
		KD_LOGI("allocated %u output frames of %zu bytes", count,
			dec->info.buffer_size);
	}

	return KD_OK;
}

int kd_dec_start(kd_dec *dec)
{
	int ret;

	if (dec == NULL)
		return KD_ERR_INVAL;

	if (dec->started)
		return KD_ERR_STATE;

	ret = kd_bufgroup_create_internal(&dec->in, dec->cfg.stream_buffers);
	if (ret != KD_OK)
		return ret;

	ret = kd_bufgroup_attach(dec->in, dec->fd, KD_DEC_IN_TYPE,
				 dec->cfg.stream_buffer_size);
	if (ret != KD_OK) {
		KD_LOGE("allocating the bitstream buffers failed: %s",
			kd_strerror(ret));
		goto free_in;
	}

	if (dec->out == NULL) {
		ret = dec_probe_output(dec);
		if (ret != KD_OK)
			goto detach_in;
	}

	ret = kd_streamon(dec->fd, KD_DEC_IN_TYPE);
	if (ret != KD_OK)
		goto unbind_out;

	/* The second of these loads the firmware */
	ret = kd_streamon(dec->fd, KD_DEC_OUT_TYPE);
	if (ret != KD_OK) {
		kd_streamoff(dec->fd, KD_DEC_IN_TYPE);
		goto unbind_out;
	}

	dec->out_streaming = true;
	dec->started = true;

	return KD_OK;

unbind_out:
	dec_unbind_output(dec);
detach_in:
	kd_bufgroup_detach(dec->in);
free_in:
	kd_bufgroup_destroy(dec->in);
	dec->in = NULL;

	return ret;
}

void kd_dec_destroy(kd_dec *dec)
{
	if (dec == NULL)
		return;

	dec_stop_output_queue(dec);

	if (dec->started) {
		kd_streamoff(dec->fd, KD_DEC_IN_TYPE);
		dec->started = false;
	}

	dec_unbind_output(dec);

	if (dec->in != NULL) {
		kd_bufgroup_detach(dec->in);
		kd_bufgroup_destroy(dec->in);
	}

	if (dec->fd >= 0)
		close(dec->fd);

	free(dec);
}

/* ========================================================================
 * Feeding the bitstream
 * ======================================================================== */

int kd_dec_send_stream(kd_dec *dec, const void *data, size_t size, int64_t pts,
		       unsigned flags)
{
	uint32_t v4l2_flags = 0;
	unsigned i;
	void *dst;

	if (dec == NULL || data == NULL || size == 0)
		return KD_ERR_INVAL;

	if (!dec->started)
		return KD_ERR_STATE;

	if (dec->draining) {
		KD_LOGE("the decoder is draining, no more data accepted");
		return KD_ERR_STATE;
	}

	if (size > dec->cfg.stream_buffer_size) {
		KD_LOGE("this packet is %zu bytes, the bitstream buffer holds "
			"%zu; raise stream_buffer_size when creating the "
			"decoder",
			size, dec->cfg.stream_buffer_size);
		return KD_ERR_INVAL;
	}

	for (i = 0; i < dec->in->count; i++)
		if (!dec->in->slots[i].queued)
			break;

	if (i == dec->in->count) {
		struct kd_dqinfo info;
		int ret = kd_bufgroup_dqbuf(dec->in, &info);

		if (ret != KD_OK)
			return ret;

		i = info.index;
	}

	/* The bitstream queue is single-planar, so plane 0 is all of it */
	dst = dec->in->slots[i].plane[0].addr;
	if (dst == NULL)
		return KD_ERR_STATE;

	memcpy(dst, data, size);

	/*
	 * On decoder input the driver maps V4L2_BUF_FLAG_KEYFRAME to
	 * MVX_BUFFER_EOF, meaning a complete frame ends with this packet.
	 * That is a different thing entirely from the forced IDR it means on
	 * encoder input (mvx_v4l2_buffer.c:187-238).
	 */
	if ((flags & KD_FLAG_END_OF_FRAME) != 0)
		v4l2_flags |= V4L2_BUF_FLAG_KEYFRAME;

	return kd_bufgroup_qbuf(dec->in, i, size, pts, v4l2_flags);
}

/* ========================================================================
 * Output frames
 * ======================================================================== */

/*
 * Answers from the moment the decoder is created: the driver works the frame
 * geometry out from the coded format and the downscale target alone, neither
 * of which involves the firmware. Before the stream has been parsed this
 * reports what was configured, after KD_ERR_SRC_CHANGE what the stream
 * actually carries.
 *
 * min_buffers is the one field the driver cannot answer that early and does
 * not announce when it changes, so it is reported against a floor instead -
 * see KD_DEC_MIN_BUFFERS_FLOOR. Allocate more than it says if frames are going
 * to be held on to, for display or anything else: the count has to cover what
 * the decoder needs plus what the application keeps.
 */
int kd_dec_get_frameinfo(kd_dec *dec, kd_dec_frameinfo *info)
{
	if (dec == NULL || info == NULL)
		return KD_ERR_INVAL;

	if (!dec->info_valid) {
		int ret = dec_refresh_frameinfo(dec);

		if (ret != KD_OK)
			return ret;
	}

	*info = dec->info;

	return KD_OK;
}

/*
 * Callable in two places.
 *
 * Before kd_dec_start(), which is the way to use it: the frames are on the
 * queue before the firmware is ever loaded, the decoder starts once and never
 * stops, and the swap below - the one piece of this file that has to step
 * around the driver - simply does not run.
 *
 * After KD_ERR_SRC_CHANGE, when the geometry turned out not to be what was
 * configured. The old group is then taken off a running queue, which is what
 * dec_stop_output_queue() exists to make safe.
 */
static int dec_swap_output(struct kd_dec *dec, kd_bufgroup *grp, bool owned)
{
	int ret;

	if (!dec->info_valid) {
		ret = dec_refresh_frameinfo(dec);
		if (ret != KD_OK)
			return ret;
	}

	if (grp->count < dec->info.min_buffers)
		KD_LOGW("%u output buffers given, the driver asks for at "
			"least %u; the pipeline may stall",
			grp->count, dec->info.min_buffers);

	dec_stop_output_queue(dec);
	dec_unbind_output(dec);

	ret = dec_bind_output(dec, grp, owned);
	if (ret != KD_OK)
		return ret;

	/* Before start the queue is brought up by kd_dec_start() together with
	 * the bitstream side, which is what loads the firmware */
	if (!dec->started)
		return KD_OK;

	ret = kd_streamon(dec->fd, KD_DEC_OUT_TYPE);
	if (ret != KD_OK) {
		dec_unbind_output(dec);
		return ret;
	}

	dec->out_streaming = true;

	return KD_OK;
}

int kd_dec_attach_output(kd_dec *dec, kd_bufgroup *grp)
{
	if (dec == NULL || grp == NULL)
		return KD_ERR_INVAL;

	return dec_swap_output(dec, grp, false);
}

/**
 * React to SOURCE_CHANGE on behalf of the application when
 * cfg.auto_output_buffers is set: allocate output frames from the VPU and
 * attach them, so KD_ERR_SRC_CHANGE never reaches the caller.
 */
static int dec_setup_auto_output(struct kd_dec *dec)
{
	kd_bufgroup *grp = NULL;
	unsigned count = dec->cfg.auto_output_buffers;
	int ret;

	if (count < dec->info.min_buffers)
		count = dec->info.min_buffers;

	ret = kd_bufgroup_create_internal(&grp, count);
	if (ret != KD_OK)
		return ret;

	ret = dec_swap_output(dec, grp, true);
	if (ret != KD_OK) {
		kd_bufgroup_destroy(grp);
		return ret;
	}

	KD_LOGI("allocated %u output frames of %zu bytes", count,
		dec->info.buffer_size);

	return KD_OK;
}

/**
 * Turn a dequeued frame buffer into a kd_frame.
 *
 * KD_ERR_AGAIN means the buffer went straight back on the queue and there is
 * nothing for the caller yet.
 */
static int dec_take_buffer(struct kd_dec *dec, const struct kd_dqinfo *info,
			   kd_frame *frame)
{
	bool last = (info->flags & V4L2_BUF_FLAG_LAST) != 0;
	const struct kd_bufslot *slot;
	unsigned p;

	if (info->bytesused == 0 && last) {
		kd_bufgroup_qbuf(dec->out, info->index, 0, 0, 0);
		dec->got_last = true;
		return KD_ERR_EOS;
	}

	/*
	 * A frame handed back unfilled. The firmware does that when it has just
	 * learned something about the stream, and this is the only place some
	 * of it surfaces: the sequence header flushes the queue without raising
	 * an event, and once real frames are flowing the driver stops flagging
	 * a shortfall altogether - mvx_session.c only looks at buffers that came
	 * back empty. So re-read the geometry on every empty buffer and judge
	 * the group again; NEED_REALLOC on top of that is the driver saying
	 * outright that it no longer fits.
	 */
	if (info->bytesused == 0 ||
	    (info->flags & KD_V4L2_BUF_FLAG_NEED_REALLOC) != 0) {
		bool flagged =
			(info->flags & KD_V4L2_BUF_FLAG_NEED_REALLOC) != 0;

		dec_refresh_frameinfo(dec);

		if (!flagged && dec_output_still_fits(dec)) {
			kd_bufgroup_qbuf(dec->out, info->index, 0, 0, 0);
			return KD_ERR_AGAIN;
		}

		KD_LOGI("the decoder returned a frame unfilled: the output "
			"buffers have to be replaced (%ux%u, %zu bytes each, "
			"at least %u of them)",
			dec->info.width, dec->info.height,
			dec->info.buffer_size, dec->info.min_buffers);

		if (dec->cfg.auto_output_buffers == 0)
			return KD_ERR_SRC_CHANGE;

		return dec_setup_auto_output(dec) == KD_OK ? KD_ERR_AGAIN :
							     KD_ERR_IO;
	}

	slot = &dec->out->slots[info->index];

	frame->index = info->index;
	frame->nplanes = dec->out->nplanes;

	for (p = 0; p < KD_FRAME_MAX_PLANES; p++) {
		frame->plane[p] = p < dec->out->nplanes ? slot->plane[p].addr :
							  NULL;
		frame->plane_size[p] = p < dec->out->nplanes ?
					       slot->plane[p].size :
					       0;
	}

	frame->data = frame->plane[0];
	frame->size = info->bytesused;
	frame->pts = info->pts;
	frame->eos = last;
	frame->_slot = info->index;

	if (last)
		dec->got_last = true;

	return KD_OK;
}

int kd_dec_get_frame(kd_dec *dec, kd_frame *frame, int timeout_ms)
{
	int remaining = timeout_ms;
	unsigned recycled = 0; /* empty buffers put back during this call */

	if (dec == NULL || frame == NULL)
		return KD_ERR_INVAL;

	if (!dec->started)
		return KD_ERR_STATE;

	if (dec->got_last)
		return KD_ERR_EOS;

	for (;;) {
		struct kd_dqinfo info;
		bool out_ready;
		short events;
		short revents = 0;
		int ret;

		/* Events come first: a resolution change has to be acted on
		 * before the next frame is taken, or that frame is wrong */
		ret = dec_drain_events(dec);
		if (ret == KD_ERR_SRC_CHANGE) {
			if (dec->cfg.auto_output_buffers == 0)
				return ret;

			ret = dec_setup_auto_output(dec);
			if (ret != KD_OK)
				return ret;

			continue;
		}

		out_ready = dec->out_streaming;

		if (out_ready) {
			ret = kd_bufgroup_dqbuf(dec->out, &info);

			if (ret == KD_OK) {
				ret = dec_take_buffer(dec, &info, frame);

				if (ret != KD_ERR_AGAIN)
					return ret;

				/*
				 * The firmware empties the whole queue in one
				 * go, so the rest are waiting right behind
				 * this one and are worth collecting now. Past
				 * a full round there is nothing left and
				 * retrying would only spin.
				 */
				if (++recycled < dec->out->count)
					continue;

				return KD_ERR_AGAIN;
			}

			if (ret != KD_ERR_AGAIN)
				return ret;
		}

		if (remaining == 0)
			return KD_ERR_AGAIN;

		/*
		 * POLLIN cannot be waited on before the output queue is
		 * streaming: vb2 answers POLLERR for a queue that is not
		 * running. Only events are worth waiting for at that point.
		 */
		events = POLLPRI;
		if (out_ready)
			events |= POLLIN;

		ret = kd_poll(dec->fd, events, remaining, &revents);
		if (ret != KD_OK)
			return ret;

		if ((revents & POLLERR) != 0 && !out_ready) {
			/* Frame queue not carrying frames yet: this POLLERR is
			 * expected, treat it as no event */
			revents &= (short)~POLLERR;
			if (revents == 0)
				return KD_ERR_AGAIN;
		}

		if ((revents & POLLERR) != 0) {
			KD_LOGE("the decoder reported an error (poll returned "
				"POLLERR), see dmesg | grep -i mvx");
			return KD_ERR_IO;
		}

		if (remaining > 0) {
			/*
			 * One poll round counts as the whole wait; the time
			 * left is not tracked precisely. If the next round
			 * still finds nothing the call times out instead of
			 * blocking on.
			 */
			remaining = 0;
		}
	}
}

int kd_dec_release_frame(kd_dec *dec, kd_frame *frame)
{
	if (dec == NULL || frame == NULL || dec->out == NULL)
		return KD_ERR_INVAL;

	if (frame->_slot >= dec->out->count)
		return KD_ERR_INVAL;

	return kd_bufgroup_qbuf(dec->out, frame->_slot, 0, 0, 0);
}

int kd_dec_get_fd(kd_dec *dec)
{
	return dec != NULL ? dec->fd : -1;
}

int kd_dec_stop(kd_dec *dec)
{
	struct v4l2_decoder_cmd cmd;

	if (dec == NULL)
		return KD_ERR_INVAL;

	if (!dec->started)
		return KD_ERR_STATE;

	if (dec->draining)
		return KD_OK;

	memset(&cmd, 0, sizeof(cmd));
	cmd.cmd = V4L2_DEC_CMD_STOP;

	if (kd_ioctl(dec->fd, VIDIOC_DECODER_CMD, &cmd) < 0) {
		KD_LOGE("DEC_CMD_STOP failed: %s", strerror(errno));
		return kd_errno_to_err(errno);
	}

	dec->draining = true;

	return KD_OK;
}
