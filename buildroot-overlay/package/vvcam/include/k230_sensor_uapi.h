/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef K230_SENSOR_UAPI_H
#define K230_SENSOR_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>
#include <linux/videodev2.h>

/*
 * Private subdev ioctls.
 * S_MODE selects a mode and updates the subdev format. The register table
 * is written by S_STREAM. CHECK_CONN returns 1 when the chip id matches.
 */

#define K230_SENSOR_IOC_G_INFO		_IOR('V', BASE_VIDIOC_PRIVATE + 0, struct k230_sensor_info)
#define K230_SENSOR_IOC_ENUM_MODE	_IOWR('V', BASE_VIDIOC_PRIVATE + 1, struct k230_sensor_mode_info)
#define K230_SENSOR_IOC_G_MODE		_IOR('V', BASE_VIDIOC_PRIVATE + 2, struct k230_sensor_mode_info)
#define K230_SENSOR_IOC_S_MODE		_IOW('V', BASE_VIDIOC_PRIVATE + 3, __u32)
#define K230_SENSOR_IOC_S_STREAM	_IOW('V', BASE_VIDIOC_PRIVATE + 4, __u32)
#define K230_SENSOR_IOC_G_REG		_IOWR('V', BASE_VIDIOC_PRIVATE + 5, struct k230_sensor_reg)
#define K230_SENSOR_IOC_S_REG		_IOW('V', BASE_VIDIOC_PRIVATE + 6, struct k230_sensor_reg)
#define K230_SENSOR_IOC_CHECK_CONN	_IOR('V', BASE_VIDIOC_PRIVATE + 7, __u32)

/* hdr_mode / stitching_mode match the ISI enums. */
#define K230_SENSOR_HDR_LINEAR		0
#define K230_SENSOR_HDR_STITCH		1
#define K230_SENSOR_STITCH_3DOL		1
#define K230_SENSOR_STITCH_L_AND_S	6

/*
 * u32[4], indices 0/1/2 are long/short/very-short. Present only when the
 * port has an HDR mode. One S_EXT_CTRLS carries both.
 *
 * These sit at V4L2_CID_USER_BASE + 0x1180/0x1181. vvcam_cid.h owns
 * 0x00980900 (sensor target), +0x2100 (AWB) and +0x2900 (cproc).
 * Do not reuse those offsets here.
 */
#define K230_CID_HDR_EXPOSURE		(V4L2_CID_USER_BASE + 0x1180)
#define K230_CID_HDR_ANALOGUE_GAIN	(V4L2_CID_USER_BASE + 0x1181)

/* Debug register access. val is one byte. S_REG requires CAP_SYS_ADMIN. */
struct k230_sensor_reg {
	__u32 addr;
	__u32 val;
};

struct k230_sensor_info {
	char name[32];
	__u32 chip_id;
	__u32 csi_id;
	__u32 i2c_bus;
	__u32 i2c_addr;
	__u32 mclk_id;
	__u32 use_chip_clk;
	__u32 num_modes;
	__u32 cur_mode;
	/*
	 * reserved[0] port lane count
	 * reserved[1] CSI-2 data type of the current mode
	 *            (0x2b RAW10, 0x2c RAW12, 0x1e YUV422 8-bit)
	 * reserved[2] frame-desc entry count (1 for linear)
	 */
	__u32 reserved[8];
};

struct k230_sensor_mode_info {
	__u32 index;
	__u32 width;
	__u32 height;
	__u32 bit_width;
	__u32 bayer;
	__u32 lanes;
	__u32 phy_freq_mhz;
	__u32 link_freq_hz;
	__u32 mclk_sel;
	__u32 mclk_div;
	__u32 hts;
	__u32 vts;
	__u32 fps_x1000;
	__u32 min_fps_x1000;
	__u32 max_fps_x1000;
	__u32 line_time_ns;
	__u32 exp_line_min;
	__u32 exp_line_max;
	__u32 exp_line_step;
	__u32 gain_min_x1000;
	__u32 gain_max_x1000;
	__u32 gain_step_x1e6;
	__u32 again_min_x1000;
	__u32 again_max_x1000;
	__u32 again_step_x1e6;
	__u32 dgain_min_x1000;
	__u32 dgain_max_x1000;
	__u32 dgain_step_x1e6;
	__u32 cur_exp_line;
	__u32 cur_again_x1000;
	__u32 cur_dgain_x1000;
	__u32 int_time_delay_frame;
	__u32 gain_delay_frame;
	__u32 hdr_mode;
	__u32 stitching_mode;
	__u32 exp_num;
	__u32 color_type;
	__u32 exp_long_min;
	__u32 exp_long_max;
	__u32 exp_short_min;
	__u32 exp_short_max;
	__u32 exp_vs_min;
	__u32 exp_vs_max;
	__u32 hdr_ratio_locked;
	__u32 hdr_ratio_ls_x1000;
	__u32 hdr_ratio_svs_x1000;
	__u32 cur_exp_line_l;
	__u32 cur_exp_line_s;
	__u32 cur_exp_line_vs;
	__u32 cur_again_l_x1000;
	__u32 cur_again_s_x1000;
	__u32 cur_again_vs_x1000;
	__u32 reserved[4];
};

#endif
