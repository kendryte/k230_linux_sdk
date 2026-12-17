// SPDX-License-Identifier: GPL-2.0
/*
 * V4L2 subdev for a detected camera port. S_STREAM powers the sensor,
 * checks the chip id, and writes the current mode's register table.
 */

#include <linux/capability.h>
#include <linux/i2c.h>
#include <linux/of.h>
#include <linux/pm_runtime.h>
#include <media/v4l2-async.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-event.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#include "k230_sensor.h"
#include "k230_sensor_uapi.h"

struct k230_sensor_video {
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler hdl;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *again;
	struct v4l2_ctrl *dgain;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hdr_exp;
	struct v4l2_ctrl *hdr_again;
	/* v4l2_ctrl_cluster keeps this pointer for the life of the controls. */
	struct v4l2_ctrl *ae_cluster[5];
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *link_freq;
	struct i2c_client *client;
	struct regmap *regmap;
	struct k230_sensor sensor;
	struct k230_cam_port *port;
	unsigned int cur;
	unsigned int open_count;
	bool hflip;
	bool vflip;
	bool streaming;
	bool rpm;
	bool registered;
	s64 link_menu[K230_MAX_MODES];
	unsigned int n_link;
};

static inline struct k230_sensor_video *sd_video(struct v4l2_subdev *sd)
{
	return container_of(sd, struct k230_sensor_video, sd);
}

static const struct k230_sensor_mode *
k230_kept(struct k230_cam_port *port, unsigned int index)
{
	unsigned int i, n = 0;

	for (i = 0; i < port->n_results; i++) {
		if (port->results[i].reason)
			continue;
		if (n == index)
			return port->results[i].mode;
		n++;
	}
	return NULL;
}

static u32 k230_bit(const struct k230_sensor_mode *m)
{
	return m->bit_width ? m->bit_width : 10;
}

static u32 k230_vts(const struct k230_sensor_mode *m)
{
	return m->vts ? m->vts : m->height + 16;
}

static u32 k230_exp_min(const struct k230_sensor_mode *m)
{
	if (m->exp_num > 1 && m->exp_long_min)
		return m->exp_long_min;
	return m->exp_min ? m->exp_min : 1;
}

static u32 k230_exp_step(const struct k230_sensor_mode *m)
{
	return m->exp_step ? m->exp_step : 1;
}

static u32 k230_margin(const struct k230_sensor_mode *m)
{
	return m->exp_max_margin ? m->exp_max_margin : 1;
}

static u32 k230_exp_max(const struct k230_sensor_mode *m, u32 vblank)
{
	u32 margin = k230_margin(m);
	u32 vts = m->height + vblank;

	if (m->exp_num > 1 && m->exp_long_max)
		return m->exp_long_max;
	return vts > margin ? vts - margin : 1;
}

/* HDR line counts are aligned. The new default has to sit on that grid. */
static s32 k230_exp_def(const struct k230_sensor_mode *m, s32 cur, u32 max)
{
	u32 min = k230_exp_min(m);
	u32 step = k230_exp_step(m);
	u32 v;

	if (cur < (s32)min)
		v = min;
	else if ((u32)cur > max)
		v = max;
	else
		v = cur;
	if (step > 1 && v >= min)
		v = min + (v - min) / step * step;
	return v;
}

static u32 k230_vblank_max(const struct k230_sensor_mode *m)
{
	if (m->height >= 65535)
		return 0;
	return 65535 - m->height;
}

static u32 k230_line_ns(const struct k230_sensor_mode *m)
{
	if (m->line_time_ns)
		return m->line_time_ns;
	if (!m->fps_x1000)
		return 10000;
	return DIV_ROUND_CLOSEST_ULL(1000000000000ULL,
				     (u64)m->fps_x1000 * k230_vts(m));
}

/* A 1-line start leaves the frame black, and AE does not move while the
 * statistics stay at zero. 10 ms is inside the range and gives AE a picture.
 */
static u32 k230_exp_default(const struct k230_sensor_mode *m)
{
	u32 min = k230_exp_min(m);
	u32 max = k230_exp_max(m, k230_vts(m) - m->height);
	u32 ns = k230_line_ns(m);
	u32 lines;

	if (!ns)
		return min;
	lines = DIV_ROUND_CLOSEST(10000000u, ns);
	if (lines < min)
		lines = min;
	if (lines > max)
		lines = max;
	if (k230_exp_step(m) > 1)
		lines = min + (lines - min) / k230_exp_step(m) * k230_exp_step(m);
	return lines;
}

static u64 k230_pixel_rate(const struct k230_sensor_mode *m)
{
	u32 line = k230_line_ns(m);

	if (!line)
		return m->width;
	return DIV_ROUND_CLOSEST_ULL((u64)m->width * 1000000000ULL, line);
}

static u32 k230_phy(const struct k230_sensor_mode *m)
{
	if (m->phy_freq_mhz)
		return m->phy_freq_mhz;
	return m->link_freq >= 500000000ULL ? 1200 : 800;
}

/* Index order matches RTOS VICAP_MIRROR_NONE / HOR / VER / BOTH. */
static u8 k230_bayer(const struct k230_sensor_video *video,
		     const struct k230_sensor_mode *m)
{
	const struct k230_sensor_desc *desc = video->port->sensor;
	unsigned int i = (video->hflip ? 1 : 0) + (video->vflip ? 2 : 0);

	if (m && m->bayer)
		return m->bayer[i];
	if (!desc)
		return K230_BAYER_RGGB;
	return desc->bayer[i];
}

static u32 k230_mbus_code(const struct k230_sensor_mode *m, u8 bayer)
{
	static const u32 code10[] = {
		MEDIA_BUS_FMT_SRGGB10_1X10, MEDIA_BUS_FMT_SGRBG10_1X10,
		MEDIA_BUS_FMT_SGBRG10_1X10, MEDIA_BUS_FMT_SBGGR10_1X10,
	};
	static const u32 code12[] = {
		MEDIA_BUS_FMT_SRGGB12_1X12, MEDIA_BUS_FMT_SGRBG12_1X12,
		MEDIA_BUS_FMT_SGBRG12_1X12, MEDIA_BUS_FMT_SBGGR12_1X12,
	};
	const u32 *code;

	if (m && m->bus_fmt == K230_BUS_YUV422_8)
		return MEDIA_BUS_FMT_YUYV8_1X16;
	code = k230_bit(m) >= 12 ? code12 : code10;
	return code[bayer & 3];
}

/* Modes of one sensor can differ in CFA phase, so size enumeration only
 * filters on bit depth.
 */
static bool k230_code_any_bayer(const struct k230_sensor_mode *m, u32 code)
{
	u8 b;

	if (m && m->bus_fmt == K230_BUS_YUV422_8)
		return code == MEDIA_BUS_FMT_YUYV8_1X16;
	for (b = 0; b < 4; b++)
		if (code == k230_mbus_code(m, b))
			return true;
	return false;
}

static u32 k230_data_type(const struct k230_sensor_mode *m)
{
	/* CSI-2: YUV422 8-bit is 0x1e. Bayer is RAW12 0x2c or RAW10 0x2b. */
	if (m && m->bus_fmt == K230_BUS_YUV422_8)
		return 0x1e;
	return k230_bit(m) >= 12 ? 0x2c : 0x2b;
}

static void k230_fill_fmt(struct k230_sensor_video *video,
			  const struct k230_sensor_mode *m,
			  struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = m->width;
	fmt->height = m->height;
	fmt->code = k230_mbus_code(m, k230_bayer(video, m));
	fmt->field = V4L2_FIELD_NONE;
	if (m->bus_fmt == K230_BUS_YUV422_8) {
		fmt->colorspace = V4L2_COLORSPACE_SMPTE170M;
		fmt->ycbcr_enc = V4L2_YCBCR_ENC_601;
		fmt->quantization = V4L2_QUANTIZATION_LIM_RANGE;
		fmt->xfer_func = V4L2_XFER_FUNC_709;
	} else {
		fmt->colorspace = V4L2_COLORSPACE_RAW;
		fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
		fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
		fmt->xfer_func = V4L2_XFER_FUNC_NONE;
	}
}

static void k230_apply_mode_ctrls(struct k230_sensor_video *video,
				  const struct k230_sensor_mode *m)
{
	u32 vblank = k230_vts(m) - m->height;
	u32 exp_max = k230_exp_max(m, vblank);
	unsigned int i;

	if (!video->exposure)
		return;

	__v4l2_ctrl_modify_range(video->vblank, 0, k230_vblank_max(m), 1, vblank);
	__v4l2_ctrl_s_ctrl(video->vblank, vblank);
	__v4l2_ctrl_modify_range(video->exposure, k230_exp_min(m), exp_max,
				 k230_exp_step(m),
				 m->exp_num > 1 ?
				 k230_exp_def(m, video->exposure->val, exp_max) :
				 min_t(s32, video->exposure->val, exp_max));
	__v4l2_ctrl_s_ctrl_int64(video->pixel_rate, k230_pixel_rate(m));
	for (i = 0; i < video->n_link; i++) {
		if (video->link_menu[i] == m->link_freq) {
			__v4l2_ctrl_s_ctrl(video->link_freq, i);
			break;
		}
	}
}

static int k230_select_mode(struct k230_sensor_video *video, unsigned int index,
			    struct v4l2_subdev_state *state)
{
	struct k230_cam_port *port = video->port;
	const struct k230_sensor_mode *m = k230_kept(port, index);
	struct v4l2_mbus_framefmt *fmt;

	if (!m)
		return -EINVAL;
	video->cur = index;
	if (state) {
		fmt = v4l2_subdev_get_pad_format(&video->sd, state, 0);
		k230_fill_fmt(video, m, fmt);
	}
	k230_apply_mode_ctrls(video, m);
	return 0;
}

static int k230_init_cfg(struct v4l2_subdev *sd, struct v4l2_subdev_state *state)
{
	struct k230_sensor_video *video = sd_video(sd);
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_get_pad_format(sd, state, 0);
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);

	if (!m)
		return -EINVAL;
	k230_fill_fmt(video, m, fmt);
	return 0;
}

static int k230_enum_mbus_code(struct v4l2_subdev *sd,
			       struct v4l2_subdev_state *state,
			       struct v4l2_subdev_mbus_code_enum *code)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);

	if (code->index || code->pad || !m)
		return -EINVAL;
	code->code = k230_mbus_code(m, k230_bayer(video, m));
	return 0;
}

static int k230_enum_frame_size(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_frame_size_enum *fse)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m;
	unsigned int i, seen = 0;

	if (fse->pad)
		return -EINVAL;
	for (i = 0; i < video->port->n_modes; i++) {
		unsigned int j;
		bool dup = false;

		m = k230_kept(video->port, i);
		if (!m || !k230_code_any_bayer(m, fse->code))
			continue;
		for (j = 0; j < i; j++) {
			const struct k230_sensor_mode *prev = k230_kept(video->port, j);

			if (prev && prev->width == m->width && prev->height == m->height) {
				dup = true;
				break;
			}
		}
		if (dup)
			continue;
		if (seen == fse->index) {
			fse->min_width = fse->max_width = m->width;
			fse->min_height = fse->max_height = m->height;
			return 0;
		}
		seen++;
	}
	return -EINVAL;
}

static int k230_enum_frame_interval(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *state,
				    struct v4l2_subdev_frame_interval_enum *fie)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m;
	unsigned int i, seen = 0;

	if (fie->pad)
		return -EINVAL;
	for (i = 0; i < video->port->n_modes; i++) {
		m = k230_kept(video->port, i);
		if (!m || m->width != fie->width || m->height != fie->height)
			continue;
		if (seen == fie->index) {
			fie->interval.numerator = 1000;
			fie->interval.denominator = m->fps_x1000 ? m->fps_x1000 : 1000;
			return 0;
		}
		seen++;
	}
	return -EINVAL;
}

static int k230_set_fmt(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			struct v4l2_subdev_format *format)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *best = NULL;
	unsigned int best_i = 0, i;
	u32 best_dist = U32_MAX;

	if (format->pad)
		return -EINVAL;
	for (i = 0; i < video->port->n_modes; i++) {
		const struct k230_sensor_mode *m = k230_kept(video->port, i);
		u32 dist;

		if (!m)
			continue;
		dist = abs((int)m->width - (int)format->format.width) +
		       abs((int)m->height - (int)format->format.height);
		if (dist < best_dist) {
			best = m;
			best_i = i;
			best_dist = dist;
		}
	}
	if (!best)
		return -EINVAL;
	video->cur = best_i;
	k230_fill_fmt(video, best, &format->format);
	*v4l2_subdev_get_pad_format(sd, state, 0) = format->format;
	k230_apply_mode_ctrls(video, best);
	return 0;
}

static int k230_get_fmt(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			struct v4l2_subdev_format *format)
{
	if (format->pad)
		return -EINVAL;
	format->format = *v4l2_subdev_get_pad_format(sd, state, 0);
	return 0;
}

static int k230_get_selection(struct v4l2_subdev *sd,
			      struct v4l2_subdev_state *state,
			      struct v4l2_subdev_selection *sel)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);

	if (sel->pad || !m)
		return -EINVAL;
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = m->width;
		sel->r.height = m->height;
		return 0;
	default:
		return -EINVAL;
	}
}

static int k230_get_mbus_config(struct v4l2_subdev *sd, unsigned int pad,
				struct v4l2_mbus_config *cfg)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);

	if (pad || !m)
		return -EINVAL;
	cfg->type = V4L2_MBUS_CSI2_DPHY;
	cfg->bus.mipi_csi2.num_data_lanes = m->lanes;
	return 0;
}

static int k230_get_frame_desc(struct v4l2_subdev *sd, unsigned int pad,
			       struct v4l2_mbus_frame_desc *fd)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);
	unsigned int i;

	if (pad || !m)
		return -EINVAL;
	fd->type = V4L2_MBUS_FRAME_DESC_TYPE_CSI2;
	fd->num_entries = m->exp_num ? m->exp_num : 1;
	if (fd->num_entries > V4L2_FRAME_DESC_ENTRY_MAX)
		fd->num_entries = V4L2_FRAME_DESC_ENTRY_MAX;
	for (i = 0; i < fd->num_entries; i++) {
		fd->entry[i].bus.csi2.vc = i;
		fd->entry[i].bus.csi2.dt = k230_data_type(m);
		fd->entry[i].pixelcode = k230_mbus_code(m, k230_bayer(video, m));
	}
	return 0;
}

static int k230_g_frame_interval(struct v4l2_subdev *sd,
				 struct v4l2_subdev_frame_interval *fi)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);

	if (fi->pad || !m)
		return -EINVAL;
	fi->interval.numerator = 1000;
	fi->interval.denominator = m->fps_x1000 ? m->fps_x1000 : 1000;
	return 0;
}

static int k230_s_frame_interval(struct v4l2_subdev *sd,
				 struct v4l2_subdev_frame_interval *fi)
{
	struct k230_sensor_video *video = sd_video(sd);
	const struct k230_sensor_mode *cur, *m;
	unsigned int i, best = 0;
	u32 want, best_delta = U32_MAX;
	int ret = -EINVAL;

	if (fi->pad)
		return -EINVAL;

	mutex_lock(&video->port->lock);
	cur = k230_kept(video->port, video->cur);
	if (!cur)
		goto out;
	/*
	 * A zero field asks the driver to keep the current interval and
	 * write that interval back. v4l2-compliance checks this.
	 */
	if (!fi->interval.numerator || !fi->interval.denominator) {
		fi->interval.numerator = 1000;
		fi->interval.denominator = cur->fps_x1000 ? cur->fps_x1000 : 1000;
		ret = 0;
		goto out;
	}
	want = div_u64((u64)fi->interval.denominator * 1000, fi->interval.numerator);
	for (i = 0; i < video->port->n_modes; i++) {
		u32 delta;

		m = k230_kept(video->port, i);
		if (!m || m->width != cur->width || m->height != cur->height)
			continue;
		delta = abs((int)m->fps_x1000 - (int)want);
		if (delta < best_delta) {
			best = i;
			best_delta = delta;
		}
	}
	ret = k230_select_mode(video, best, v4l2_subdev_get_locked_active_state(sd));
	m = k230_kept(video->port, video->cur);
	if (!ret && m) {
		fi->interval.numerator = 1000;
		fi->interval.denominator = m->fps_x1000;
	}
out:
	mutex_unlock(&video->port->lock);
	return ret;
}

static const struct v4l2_subdev_pad_ops k230_pad_ops = {
	.init_cfg = k230_init_cfg,
	.enum_mbus_code = k230_enum_mbus_code,
	.enum_frame_size = k230_enum_frame_size,
	.enum_frame_interval = k230_enum_frame_interval,
	.get_fmt = k230_get_fmt,
	.set_fmt = k230_set_fmt,
	.get_selection = k230_get_selection,
	.get_mbus_config = k230_get_mbus_config,
	.get_frame_desc = k230_get_frame_desc,
};

static int k230_set_streaming(struct k230_sensor_video *video, bool on);

static int k230_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct k230_sensor_video *video = sd_video(sd);
	int ret;

	mutex_lock(&video->port->lock);
	ret = k230_set_streaming(video, enable);
	mutex_unlock(&video->port->lock);
	return ret;
}

static const struct v4l2_subdev_video_ops k230_video_ops = {
	.g_frame_interval = k230_g_frame_interval,
	.s_frame_interval = k230_s_frame_interval,
	.s_stream = k230_s_stream,
};

static int k230_apply_ae(struct k230_sensor_video *video)
{
	const struct k230_sensor_desc *desc = video->port->sensor;
	const struct k230_sensor_ops *ops;
	const struct k230_sensor_mode *m;
	struct k230_sensor *sensor = &video->sensor;
	u32 applied = 0;
	int ret = 0;

	if (!video->streaming || !desc || !desc->ops)
		return 0;
	ops = desc->ops;
	m = k230_kept(video->port, video->cur);
	sensor->regmap = video->regmap;
	sensor->port = video->port;
	if (ops->group_hold) {
		ret = ops->group_hold(sensor, true);
		if (ret)
			return ret;
	}
	if (m && m->exp_num > 1 && ops->set_hdr_exposure && video->exposure) {
		u32 lines[3], gains[3], exp_out[3] = { }, gain_out[3] = { };
		unsigned int i;
		struct v4l2_ctrl *hexp = video->hdr_exp;
		struct v4l2_ctrl *hgain = video->hdr_again;

		lines[0] = video->exposure->val;
		lines[1] = sensor->hdr_exp[1];
		lines[2] = sensor->hdr_exp[2];
		if (hexp && hexp->is_new && hexp->p_new.p_u32 &&
		    hexp->p_new.p_u32[0]) {
			for (i = 0; i < 3; i++)
				lines[i] = hexp->p_new.p_u32[i];
		}
		if (m->hdr_ratio_locked) {
			lines[1] = 0;
			lines[2] = 0;
		}
		ret = ops->set_hdr_exposure(sensor, m, lines, exp_out);
		if (!ret) {
			video->exposure->val = exp_out[0];
			if (hexp && hexp->p_new.p_u32) {
				for (i = 0; i < 3; i++)
					hexp->p_new.p_u32[i] = exp_out[i];
				hexp->p_new.p_u32[3] = 0;
			}
		}
		if (!ret && ops->set_hdr_again && video->again) {
			gains[0] = video->again->val;
			gains[1] = sensor->hdr_again[1];
			gains[2] = sensor->hdr_again[2];
			if (hgain && hgain->is_new && hgain->p_new.p_u32 &&
			    hgain->p_new.p_u32[0]) {
				for (i = 0; i < 3; i++)
					gains[i] = hgain->p_new.p_u32[i];
			}
			if (m->hdr_ratio_locked) {
				gains[1] = gains[0];
				gains[2] = gains[0];
			}
			ret = ops->set_hdr_again(sensor, m, gains, gain_out);
			if (!ret) {
				video->again->val = gain_out[0];
				if (hgain && hgain->p_new.p_u32) {
					for (i = 0; i < 3; i++)
						hgain->p_new.p_u32[i] = gain_out[i];
					hgain->p_new.p_u32[3] = 0;
				}
			}
		}
	} else if (ops->set_exposure && video->exposure && m) {
		u32 lines = video->exposure->val;
		u32 min = k230_exp_min(m);
		u32 max = k230_exp_max(m, video->vblank ? video->vblank->val : 0);

		if (lines < min)
			lines = min;
		if (lines > max)
			lines = max;
		ret = ops->set_exposure(sensor, lines, &applied);
		if (!ret)
			video->exposure->val = applied;
	}
	if (!ret && !(m && m->exp_num > 1) && ops->set_again && video->again) {
		ret = ops->set_again(sensor, video->again->val, &applied);
		if (!ret)
			video->again->val = applied;
	}
	if (!ret && ops->set_dgain && video->dgain) {
		ret = ops->set_dgain(sensor, video->dgain->val, &applied);
		if (!ret)
			video->dgain->val = applied;
	}
	if (ops->group_hold)
		ops->group_hold(sensor, false);
	return ret;
}

static int k230_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct k230_sensor_video *video =
		container_of(ctrl->handler, struct k230_sensor_video, hdl);
	struct v4l2_subdev_state *state;
	const struct k230_sensor_mode *m = k230_kept(video->port, video->cur);
	const struct k230_sensor_ops *ops = video->port->sensor ?
		video->port->sensor->ops : NULL;
	struct v4l2_mbus_framefmt *fmt;
	int ret;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
	case V4L2_CID_ANALOGUE_GAIN:
	case V4L2_CID_DIGITAL_GAIN:
	case K230_CID_HDR_EXPOSURE:
	case K230_CID_HDR_ANALOGUE_GAIN:
		return k230_apply_ae(video);
	case V4L2_CID_VBLANK:
		if (video->streaming && ops && ops->set_vts && m && m->exp_num <= 1) {
			video->sensor.regmap = video->regmap;
			video->sensor.port = video->port;
			ret = ops->set_vts(&video->sensor, m->height + ctrl->val);
			if (ret)
				return ret;
		}
		if (m && video->exposure) {
			u32 exp_max = k230_exp_max(m, ctrl->val);

			__v4l2_ctrl_modify_range(video->exposure, k230_exp_min(m),
						 exp_max, k230_exp_step(m),
						 m->exp_num > 1 ?
						 k230_exp_def(m, video->exposure->val, exp_max) :
						 video->exposure->val);
		}
		break;
	case V4L2_CID_HFLIP:
	case V4L2_CID_VFLIP: {
		bool h = video->hflip;
		bool v = video->vflip;

		if (ctrl->id == V4L2_CID_HFLIP)
			h = ctrl->val;
		else
			v = ctrl->val;
		if (video->streaming &&
		    (h != video->hflip || v != video->vflip)) {
			if (!ops || !ops->set_flip)
				return -EBUSY;
			video->sensor.regmap = video->regmap;
			video->sensor.port = video->port;
			video->sensor.hflip = h;
			video->sensor.vflip = v;
			ret = ops->set_flip(&video->sensor, h, v);
			if (ret)
				return ret;
		}
		video->hflip = h;
		video->vflip = v;
		state = v4l2_subdev_get_locked_active_state(&video->sd);
		m = k230_kept(video->port, video->cur);
		if (state && m) {
			fmt = v4l2_subdev_get_pad_format(&video->sd, state, 0);
			fmt->code = k230_mbus_code(m, k230_bayer(video, m));
		}
		break;
	}
	case V4L2_CID_TEST_PATTERN:
		if (video->streaming && ctrl->val &&
		    video->port->sensor && video->port->sensor->ops &&
		    video->port->sensor->ops->set_test_pattern) {
			video->sensor.regmap = video->regmap;
			video->sensor.port = video->port;
			return video->port->sensor->ops->set_test_pattern(
				&video->sensor, ctrl->val);
		}
		break;
	default:
		break;
	}
	return 0;
}

static const struct v4l2_ctrl_ops k230_ctrl_ops = {
	.s_ctrl = k230_s_ctrl,
};

static const struct v4l2_ctrl_config k230_hdr_exp_cfg = {
	.ops = &k230_ctrl_ops,
	.id = K230_CID_HDR_EXPOSURE,
	.name = "HDR Exposure",
	.type = V4L2_CTRL_TYPE_U32,
	.min = 0,
	.max = 65535,
	.step = 1,
	.def = 0,
	.dims = { 4 },
};

static const struct v4l2_ctrl_config k230_hdr_gain_cfg = {
	.ops = &k230_ctrl_ops,
	.id = K230_CID_HDR_ANALOGUE_GAIN,
	.name = "HDR Analogue Gain",
	.type = V4L2_CTRL_TYPE_U32,
	.min = 0,
	.max = 100000,
	.step = 1,
	.def = 0,
	.dims = { 4 },
};

static void k230_fill_mode_info(struct k230_sensor_video *video,
				unsigned int index, bool active,
				struct k230_sensor_mode_info *info)
{
	const struct k230_sensor_mode *m = k230_kept(video->port, index);
	u32 vts, again_max, dgain_max, gain_max;

	memset(info, 0, sizeof(*info));
	if (!m)
		return;
	vts = active && video->vblank ? video->vblank->val + m->height
				      : k230_vts(m);
	again_max = m->again_max_x1000 ? m->again_max_x1000 : 16000;
	dgain_max = m->dgain_max_x1000 ? m->dgain_max_x1000 : 1000;
	gain_max = m->gain_max_x1000 ? m->gain_max_x1000 : again_max;
	info->index = index;
	info->width = m->width;
	info->height = m->height;
	info->bit_width = k230_bit(m);
	info->bayer = k230_bayer(video, m);
	info->lanes = m->lanes;
	info->phy_freq_mhz = k230_phy(m);
	info->link_freq_hz = m->link_freq;
	info->mclk_sel = m->mclk.sel;
	info->mclk_div = m->mclk.div;
	info->hts = m->width;
	info->vts = vts;
	info->fps_x1000 = m->fps_x1000;
	info->min_fps_x1000 = m->fps_x1000;
	info->max_fps_x1000 = m->fps_x1000;
	info->line_time_ns = k230_line_ns(m);
	info->exp_line_min = k230_exp_min(m);
	info->exp_line_max = k230_exp_max(m, vts > m->height ? vts - m->height : 0);
	info->exp_line_step = k230_exp_step(m);
	info->gain_min_x1000 = m->gain_min_x1000 ? m->gain_min_x1000 : 1000;
	info->gain_max_x1000 = gain_max;
	info->again_min_x1000 = m->again_min_x1000 ? m->again_min_x1000 : 1000;
	info->again_max_x1000 = again_max;
	info->dgain_min_x1000 = m->dgain_min_x1000 ? m->dgain_min_x1000 : 1000;
	info->dgain_max_x1000 = dgain_max;
	info->int_time_delay_frame = m->int_time_delay_frame;
	info->gain_delay_frame = m->gain_delay_frame;
	info->hdr_mode = m->hdr_mode;
	info->stitching_mode = m->stitching_mode;
	info->exp_num = m->exp_num ? m->exp_num : 1;
	info->exp_long_min = m->exp_long_min;
	info->exp_long_max = m->exp_long_max;
	info->exp_short_min = m->exp_short_min;
	info->exp_short_max = m->exp_short_max;
	info->exp_vs_min = m->exp_vs_min;
	info->exp_vs_max = m->exp_vs_max;
	info->hdr_ratio_locked = m->hdr_ratio_locked;
	info->hdr_ratio_ls_x1000 = m->hdr_ratio_ls_x1000;
	info->hdr_ratio_svs_x1000 = m->hdr_ratio_svs_x1000;
}

static void k230_fill_current_gain(struct k230_sensor_video *video,
				   struct k230_sensor_mode_info *info)
{
	struct v4l2_ctrl *ctrl;

	if (!video->exposure)
		return;
	info->cur_exp_line = video->exposure->val;
	info->cur_exp_line_l = video->exposure->val;
	list_for_each_entry(ctrl, &video->hdl.ctrls, node) {
		if (ctrl->id == V4L2_CID_ANALOGUE_GAIN) {
			info->cur_again_x1000 = ctrl->val;
			info->cur_again_l_x1000 = ctrl->val;
		}
		if (ctrl->id == V4L2_CID_DIGITAL_GAIN)
			info->cur_dgain_x1000 = ctrl->val;
	}
	if (video->sensor.hdr_exp[0]) {
		info->cur_exp_line = video->sensor.hdr_exp[0];
		info->cur_exp_line_l = video->sensor.hdr_exp[0];
		info->cur_exp_line_s = video->sensor.hdr_exp[1];
		info->cur_exp_line_vs = video->sensor.hdr_exp[2];
	}
	if (video->sensor.hdr_again[0]) {
		info->cur_again_x1000 = video->sensor.hdr_again[0];
		info->cur_again_l_x1000 = video->sensor.hdr_again[0];
		info->cur_again_s_x1000 = video->sensor.hdr_again[1];
		info->cur_again_vs_x1000 = video->sensor.hdr_again[2];
	}
}

static int k230_power_up(struct k230_sensor_video *video)
{
	struct k230_cam_port *port = video->port;
	int ret;

	mutex_unlock(&port->lock);
	ret = pm_runtime_resume_and_get(port->dev);
	mutex_lock(&port->lock);
	return ret;
}

static void k230_power_down(struct k230_sensor_video *video)
{
	struct k230_cam_port *port = video->port;

	mutex_unlock(&port->lock);
	pm_runtime_mark_last_busy(port->dev);
	pm_runtime_put_autosuspend(port->dev);
	mutex_lock(&port->lock);
}

static int k230_check_id(struct k230_sensor_video *video)
{
	const struct k230_sensor_desc *desc = video->port->sensor;
	u32 id = 0;
	int ret;

	if (!desc || !desc->ops || !desc->ops->read_chip_id)
		return -ENODEV;
	video->sensor.regmap = video->regmap;
	video->sensor.port = video->port;
	ret = desc->ops->read_chip_id(&video->sensor, &id);
	if (ret)
		return ret;
	if ((id & desc->chip_id_mask) != (desc->chip_id & desc->chip_id_mask)) {
		dev_err(video->port->dev,
			"csi%u: chip id 0x%x, expected 0x%x, sensor not connected\n",
			video->port->csi_id, id, desc->chip_id);
		return -ENODEV;
	}
	return 0;
}

static int k230_set_streaming(struct k230_sensor_video *video, bool on)
{
	struct k230_cam_port *port = video->port;
	const struct k230_sensor_desc *desc = port->sensor;
	const struct k230_sensor_mode *mode;
	int ret = 0;

	if (!desc || !desc->ops)
		return -ENODEV;
	if (on) {
		if (video->streaming)
			return 0;
		mode = k230_kept(port, video->cur);
		if (!mode || !desc->ops->set_mode)
			return -EOPNOTSUPP;
		if (!(port->chip_clk ? mode->regs : mode->regs_xtal))
			return -EOPNOTSUPP;
		ret = k230_power_up(video);
		if (ret)
			return ret;
		ret = k230_check_id(video);
		if (!ret) {
			video->sensor.hflip = video->hflip;
			video->sensor.vflip = video->vflip;
			video->sensor.regmap = video->regmap;
			video->sensor.port = port;
			ret = desc->ops->set_mode(&video->sensor, mode);
		}
		if (!ret) {
			video->sensor.exp_line = 0;
			video->sensor.again_code = 0;
			memset(video->sensor.hdr_exp, 0, sizeof(video->sensor.hdr_exp));
			memset(video->sensor.hdr_again, 0, sizeof(video->sensor.hdr_again));
			video->sensor.frame_len = k230_vts(mode);
			video->streaming = true;
			k230_vcm_power(port, true);
			ret = __v4l2_ctrl_handler_setup(&video->hdl);
		}
		if (!ret && desc->ops->s_stream)
			ret = desc->ops->s_stream(&video->sensor, true);
		if (ret) {
			video->streaming = false;
			k230_vcm_power(port, false);
			k230_power_down(video);
			return ret;
		}
		dev_info(port->dev,
			 "csi%u %s stream on mode %u %ux%u fps %u.%03u\n",
			 port->csi_id, desc->name, video->cur,
			 mode->width, mode->height,
			 mode->fps_x1000 / 1000, mode->fps_x1000 % 1000);
		return 0;
	}
	if (!video->streaming)
		return 0;
	video->sensor.regmap = video->regmap;
	video->sensor.port = port;
	if (desc->ops->s_stream)
		desc->ops->s_stream(&video->sensor, false);
	video->streaming = false;
	k230_vcm_power(port, false);
	k230_power_down(video);
	return 0;
}

static int k230_subdev_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct k230_sensor_video *video = sd_video(sd);

	(void)fh;

	mutex_lock(&video->port->lock);
	video->open_count++;
	mutex_unlock(&video->port->lock);
	return 0;
}

static int k230_subdev_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct k230_sensor_video *video = sd_video(sd);

	(void)fh;

	mutex_lock(&video->port->lock);
	if (video->open_count)
		video->open_count--;
	if (!video->open_count && video->streaming)
		k230_set_streaming(video, false);
	mutex_unlock(&video->port->lock);
	return 0;
}

static int k230_subdev_registered(struct v4l2_subdev *sd)
{
	struct k230_sensor_video *video = sd_video(sd);

	/*
	 * The sensor is bound to the media device here, so the lens can
	 * join the same v4l2 device. A missing motor must not unbind
	 * the sensor, so the error stays in the log.
	 */
	k230_vcm_attach(video->port, sd);
	return 0;
}

static const struct v4l2_subdev_internal_ops k230_internal_ops = {
	.registered = k230_subdev_registered,
	.open = k230_subdev_open,
	.close = k230_subdev_close,
};

static long k230_ioctl(struct v4l2_subdev *sd, unsigned int cmd, void *arg)
{
	struct k230_sensor_video *video = sd_video(sd);
	struct k230_cam_port *port = video->port;
	struct k230_sensor_info *info = arg;
	struct k230_sensor_mode_info *mode = arg;
	const struct k230_sensor_mode *m;
	u32 index;
	long ret = 0;

	mutex_lock(&port->lock);
	switch (cmd) {
	case K230_SENSOR_IOC_G_INFO:
		memset(info, 0, sizeof(*info));
		strscpy(info->name, port->sensor_name, sizeof(info->name));
		info->chip_id = port->chip_id;
		info->csi_id = port->csi_id;
		info->i2c_bus = port->i2c_bus;
		info->i2c_addr = port->i2c_addr;
		info->mclk_id = port->mclk_id;
		info->use_chip_clk = port->chip_clk;
		info->num_modes = port->n_modes;
		info->cur_mode = video->cur;
		info->reserved[0] = port->lanes;
		m = k230_kept(port, video->cur);
		info->reserved[1] = m ? k230_data_type(m) : 0;
		info->reserved[2] = m && m->exp_num ? m->exp_num : 1;
		break;
	case K230_SENSOR_IOC_ENUM_MODE:
		if (mode->index >= port->n_modes) {
			ret = -EINVAL;
			break;
		}
		k230_fill_mode_info(video, mode->index, false, mode);
		break;
	case K230_SENSOR_IOC_G_MODE:
		k230_fill_mode_info(video, video->cur, true, mode);
		k230_fill_current_gain(video, mode);
		break;
	case K230_SENSOR_IOC_S_MODE:
		index = *(u32 *)arg;
		if (video->streaming) {
			ret = -EBUSY;
			break;
		}
		if (index >= port->n_modes) {
			ret = -EINVAL;
			break;
		}
		ret = k230_select_mode(video, index,
				       v4l2_subdev_get_locked_active_state(sd));
		break;
	case K230_SENSOR_IOC_S_STREAM:
		ret = k230_set_streaming(video, *(u32 *)arg ? true : false);
		break;
	case K230_SENSOR_IOC_G_REG:
	case K230_SENSOR_IOC_S_REG: {
		struct k230_sensor_reg *reg = arg;
		bool was_streaming = video->streaming;
		u64 raw = 0;
		int err = 0;

		if (cmd == K230_SENSOR_IOC_S_REG && !capable(CAP_SYS_ADMIN)) {
			ret = -EPERM;
			break;
		}
		if (!was_streaming) {
			ret = k230_power_up(video);
			if (ret)
				break;
		}
		video->sensor.regmap = video->regmap;
		if (cmd == K230_SENSOR_IOC_G_REG) {
			ret = k230_cci_read(video->regmap, CCI_REG8(reg->addr), &raw);
			if (!ret)
				reg->val = raw & 0xff;
		} else {
			cci_write(video->regmap, CCI_REG8(reg->addr), reg->val & 0xff, &err);
			ret = err;
			video->sensor.exp_line = 0;
			video->sensor.again_code = 0;
			memset(video->sensor.hdr_exp, 0, sizeof(video->sensor.hdr_exp));
			memset(video->sensor.hdr_again, 0, sizeof(video->sensor.hdr_again));
		}
		if (!was_streaming)
			k230_power_down(video);
		break;
	}
	case K230_SENSOR_IOC_CHECK_CONN:
		if (!video->streaming) {
			ret = k230_power_up(video);
			if (ret) {
				*(u32 *)arg = 0;
				ret = 0;
				break;
			}
		}
		ret = k230_check_id(video);
		*(u32 *)arg = ret ? 0 : 1;
		if (!video->streaming)
			k230_power_down(video);
		ret = 0;
		break;
	default:
		ret = -ENOTTY;
		break;
	}
	mutex_unlock(&port->lock);
	return ret;
}

static const struct v4l2_subdev_core_ops k230_core_ops = {
	.ioctl = k230_ioctl,
	.subscribe_event = v4l2_ctrl_subdev_subscribe_event,
	.unsubscribe_event = v4l2_event_subdev_unsubscribe,
};

static const struct v4l2_subdev_ops k230_subdev_ops = {
	.core = &k230_core_ops,
	.video = &k230_video_ops,
	.pad = &k230_pad_ops,
};

static int k230_video_controls(struct k230_sensor_video *video)
{
	struct k230_cam_port *port = video->port;
	const struct k230_sensor_mode *m = k230_kept(port, 0);
	struct v4l2_ctrl_handler *hdl = &video->hdl;
	struct v4l2_fwnode_device_properties props;
	struct v4l2_ctrl *hblank;
	u32 again_max, dgain_max, i;
	int ret;

	if (!m)
		return -EINVAL;
	for (i = 0; i < port->n_modes && video->n_link < K230_MAX_MODES; i++) {
		const struct k230_sensor_mode *mode = k230_kept(port, i);
		unsigned int j;
		bool dup = false;

		if (!mode)
			continue;
		for (j = 0; j < video->n_link; j++) {
			if (video->link_menu[j] == mode->link_freq)
				dup = true;
		}
		if (!dup)
			video->link_menu[video->n_link++] = mode->link_freq;
	}

	v4l2_ctrl_handler_init(hdl, 16);
	hdl->lock = &port->lock;
	again_max = m->again_max_x1000 ? m->again_max_x1000 : 16000;
	dgain_max = m->dgain_max_x1000 ? m->dgain_max_x1000 : 1000;
	video->vblank = v4l2_ctrl_new_std(hdl, &k230_ctrl_ops, V4L2_CID_VBLANK,
					  0, k230_vblank_max(m), 1,
					  k230_vts(m) - m->height);
	video->exposure = v4l2_ctrl_new_std(hdl, &k230_ctrl_ops, V4L2_CID_EXPOSURE,
					    k230_exp_min(m), k230_exp_max(m, k230_vts(m) - m->height),
					    k230_exp_step(m), k230_exp_default(m));
	video->again = v4l2_ctrl_new_std(hdl, &k230_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
					 m->again_min_x1000 ? m->again_min_x1000 : 1000,
					 again_max, 1,
					 m->again_min_x1000 ? m->again_min_x1000 : 1000);
	if (m->dgain_max_x1000)
		video->dgain = v4l2_ctrl_new_std(hdl, &k230_ctrl_ops,
						 V4L2_CID_DIGITAL_GAIN,
						 m->dgain_min_x1000 ? m->dgain_min_x1000 : 1000,
						 dgain_max, 1,
						 m->dgain_min_x1000 ? m->dgain_min_x1000 : 1000);
	for (i = 0; i < port->n_modes && !video->hdr_exp; i++) {
		const struct k230_sensor_mode *hm = k230_kept(port, i);

		if (!hm || hm->exp_num <= 1)
			continue;
		video->hdr_exp = v4l2_ctrl_new_custom(hdl, &k230_hdr_exp_cfg, NULL);
		video->hdr_again = v4l2_ctrl_new_custom(hdl, &k230_hdr_gain_cfg, NULL);
	}
	if (video->exposure && video->again) {
		unsigned int n = 0;

		video->ae_cluster[n++] = video->exposure;
		video->ae_cluster[n++] = video->again;
		if (video->dgain)
			video->ae_cluster[n++] = video->dgain;
		if (video->hdr_exp)
			video->ae_cluster[n++] = video->hdr_exp;
		if (video->hdr_again)
			video->ae_cluster[n++] = video->hdr_again;
		v4l2_ctrl_cluster(n, video->ae_cluster);
	}
	hblank = v4l2_ctrl_new_std(hdl, NULL, V4L2_CID_HBLANK, 0, 0, 1, 0);
	if (hblank)
		hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	video->pixel_rate = v4l2_ctrl_new_std(hdl, NULL, V4L2_CID_PIXEL_RATE,
					      1, 8000000000LL, 1,
					      k230_pixel_rate(m));
	video->link_freq = v4l2_ctrl_new_int_menu(hdl, NULL, V4L2_CID_LINK_FREQ,
						  video->n_link - 1, 0,
						  video->link_menu);
	v4l2_ctrl_new_std(hdl, &k230_ctrl_ops, V4L2_CID_HFLIP, 0, 1, 1, 0);
	v4l2_ctrl_new_std(hdl, &k230_ctrl_ops, V4L2_CID_VFLIP, 0, 1, 1, 0);
	if (port->sensor && port->sensor->ops && port->sensor->ops->set_test_pattern) {
		static const char * const pattern_menu[] = {
			"Disabled",
			"Color bar",
		};

		v4l2_ctrl_new_std_menu_items(hdl, &k230_ctrl_ops,
					     V4L2_CID_TEST_PATTERN,
					     ARRAY_SIZE(pattern_menu) - 1, 0, 0,
					     pattern_menu);
	}
	ret = v4l2_fwnode_device_parse(port->dev, &props);
	if (ret)
		return ret;
	ret = v4l2_ctrl_new_fwnode_properties(hdl, &k230_ctrl_ops, &props);
	if (ret)
		return ret;
	if (hdl->error)
		return hdl->error;
	v4l2_ctrl_handler_setup(hdl);
	return 0;
}

static void k230_video_destroy(struct k230_sensor_video *video)
{
	if (!video)
		return;
	if (video->streaming) {
		mutex_lock(&video->port->lock);
		k230_set_streaming(video, false);
		mutex_unlock(&video->port->lock);
	}
	k230_vcm_detach(video->port);
	if (video->rpm) {
		pm_runtime_disable(video->port->dev);
		video->rpm = false;
	}
	if (video->registered)
		v4l2_async_unregister_subdev(&video->sd);
	if (video->sd.active_state)
		v4l2_subdev_cleanup(&video->sd);
	media_entity_cleanup(&video->sd.entity);
	v4l2_ctrl_handler_free(&video->hdl);
	if (video->client)
		i2c_unregister_device(video->client);
}

int k230_sensor_v4l2_register(struct k230_cam_port *port)
{
	struct k230_sensor_video *video;
	struct i2c_adapter *adap;
	struct v4l2_subdev *sd;
	u32 def_mode = 0;
	int ret;

	if (!port->sensor || !port->n_modes)
		return 0;

	video = devm_kzalloc(port->dev, sizeof(*video), GFP_KERNEL);
	if (!video)
		return -ENOMEM;
	video->port = port;
	of_property_read_u32(port->dev->of_node, "canaan,default-mode", &def_mode);
	if (def_mode >= port->n_modes)
		def_mode = 0;
	video->cur = def_mode;

	adap = i2c_get_adapter(port->i2c_bus);
	if (!adap)
		return -ENODEV;
	video->client = i2c_new_dummy_device(adap, port->i2c_addr);
	i2c_put_adapter(adap);
	if (IS_ERR(video->client))
		return PTR_ERR(video->client);
	video->regmap = devm_cci_regmap_init_i2c(video->client,
						 port->sensor->reg_addr_bits);
	if (IS_ERR(video->regmap)) {
		ret = PTR_ERR(video->regmap);
		video->regmap = NULL;
		goto err;
	}

	ret = k230_video_controls(video);
	if (ret)
		goto err;

	sd = &video->sd;
	v4l2_subdev_init(sd, &k230_subdev_ops);
	sd->internal_ops = &k230_internal_ops;
	sd->flags = V4L2_SUBDEV_FL_HAS_DEVNODE | V4L2_SUBDEV_FL_HAS_EVENTS;
	sd->entity.function = MEDIA_ENT_F_CAM_SENSOR;
	sd->owner = THIS_MODULE;
	sd->dev = port->dev;
	sd->fwnode = port->dev->fwnode;
	sd->state_lock = &port->lock;
	sd->ctrl_handler = &video->hdl;
	snprintf(sd->name, sizeof(sd->name), "%s %d-%04x",
		 port->sensor_name, port->i2c_bus, port->i2c_addr);
	video->pad.flags = MEDIA_PAD_FL_SOURCE;
	ret = media_entity_pads_init(&sd->entity, 1, &video->pad);
	if (ret)
		goto err;

	ret = v4l2_subdev_init_finalize(sd);
	if (ret)
		goto err;
	ret = v4l2_async_register_subdev(sd);
	if (ret)
		goto err;
	video->registered = true;
	port->video = video;
	pm_runtime_set_autosuspend_delay(port->dev, 1000);
	pm_runtime_use_autosuspend(port->dev);
	pm_runtime_set_suspended(port->dev);
	pm_runtime_enable(port->dev);
	video->rpm = true;
	dev_info(port->dev, "csi%u: subdev %s\n", port->csi_id, sd->name);
	return 0;

err:
	k230_video_destroy(video);
	return ret;
}

void k230_sensor_v4l2_unregister(struct k230_cam_port *port)
{
	if (!port->video)
		return;
	k230_video_destroy(port->video);
	port->video = NULL;
}
