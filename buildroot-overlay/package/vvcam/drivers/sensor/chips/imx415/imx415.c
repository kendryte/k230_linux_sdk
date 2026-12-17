// SPDX-License-Identifier: GPL-2.0
/*
 * IMX415 identity from the RTOS driver. Address 0x37, probed after
 * GC2093 so the two do not steal each other. Presence is reset-default
 * INCKSEL4 at 0x311a equal to 0xe0, not a unique chip-id register.
 * Modes are the linear entries from the three CSI lists, plus the
 * 2-lane 1920x1080 HDR2 mode. 4-lane is
 * CSI0 only. MCLK is PLL1/4 divided by 16 (37.125 MHz); the Waveshare
 * module also has its own crystal. Linear tables and the 2-lane
 * 1920x1080 RAW12 HDR2 table are in imx415_regs.c.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"
#include "k230_sensor_uapi.h"

#define IMX415_CHIP_ID		0x0415
#define IMX415_REG_INCKSEL4	CCI_REG8(0x311a)
#define IMX415_INCKSEL4_RESET	0xe0

#define IMX415_REG_MODE		CCI_REG8(0x3000)
#define IMX415_REG_XMSTA	CCI_REG8(0x3002)
#define IMX415_REG_REVERSE	CCI_REG8(0x3030)
#define IMX415_MODE_STANDBY	0x01
#define IMX415_MODE_STREAMING	0x00
#define IMX415_XMSTA_START	0x00
#define IMX415_XMSTA_STOP	0x01

extern const struct k230_reg imx415_mipi4lane_raw10_3840x2160_30fps_mclk_37m125[];
extern const struct k230_reg imx415_mipi2lane_raw10_3840x2160_15fps_mclk_37m125[];
extern const struct k230_reg imx415_mipi2lane_raw10_3840x2160_25fps_mclk_37m125[];
extern const struct k230_reg imx415_mipi2lane_raw10_3840x2160_30fps_mclk_37m125[];
extern const struct k230_reg imx415_mipi2lane_raw10_1920x1080_30fps_mclk_37m125[];
extern const struct k230_reg imx415_mipi2lane_raw10_1280x720_30fps_mclk_37m125[];

extern const struct k230_reg imx415_mipi2lane_raw12_1920x1080_30fps_hdr2_mclk_37m125[];

#define IMX415_HDR_FSC		4500u
#define IMX415_HDR_RHS1		2229u
#define IMX415_HDR_LEF_MIN	8u
#define IMX415_HDR_LEF_MAX	(IMX415_HDR_FSC - IMX415_HDR_RHS1 - 9u)
#define IMX415_HDR_SEF_MIN	8u
#define IMX415_HDR_SEF_MAX	(IMX415_HDR_RHS1 - 9u)

/* Every IMX415 readout, including 2x2 binning, starts on a G/B row. */
static const u8 imx415_bayer_full[4] = {
	K230_BAYER_GBRG, K230_BAYER_GBRG, K230_BAYER_GBRG, K230_BAYER_GBRG,
};

/* Both clocks are 37.125 MHz, so the linear table is shared. */
#define IMX415_MODE(_type, _freq, _line, _phy, _bayer, _regs) { \
	K230_FIELDS(_type),					\
	.link_freq = (_freq),					\
	.mclk = { .sel = 9, .div = 16 },			\
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = (_phy),					\
	.vts = 2250,						\
	.line_time_ns = (_line),				\
	.exp_min = 1,						\
	.exp_max_margin = 8,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 100000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 100000,				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.bayer = (_bayer),					\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
}

/* RHS1 stays at 2229 so the long and short readout windows do not overlap. */
#define IMX415_HDR2(_type, _regs) {				\
	K230_FIELDS(_type),					\
	.link_freq = 297000000ULL,				\
	.mclk = { .sel = 9, .div = 16 },			\
	.needs_soc_mclk = false,				\
	.bit_width = 12,					\
	.phy_freq_mhz = 1800,					\
	.vts = IMX415_HDR_FSC,					\
	.line_time_ns = 7407,					\
	.exp_min = IMX415_HDR_LEF_MIN,				\
	.exp_max_margin = 8,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 100000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 100000,				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.bayer = imx415_bayer_full,				\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
	.hdr_mode = K230_SENSOR_HDR_STITCH,			\
	.stitching_mode = K230_SENSOR_STITCH_L_AND_S,		\
	.exp_num = 2,						\
	.exp_step = 2,						\
	.exp_long_min = IMX415_HDR_LEF_MIN,			\
	.exp_long_max = IMX415_HDR_LEF_MAX,			\
	.exp_short_min = IMX415_HDR_SEF_MIN,			\
	.exp_short_max = IMX415_HDR_SEF_MAX,			\
}

static const struct k230_sensor_mode imx415_modes[] = {
	IMX415_MODE(IMX415_2LANE_3840X2160_15FPS_10BIT_LINEAR,
		    297000000ULL, 29630, 891, imx415_bayer_full,
		    imx415_mipi2lane_raw10_3840x2160_15fps_mclk_37m125),
	IMX415_MODE(IMX415_2LANE_3840X2160_25FPS_10BIT_LINEAR,
		    297000000ULL, 17778, 1500, imx415_bayer_full,
		    imx415_mipi2lane_raw10_3840x2160_25fps_mclk_37m125),
	IMX415_MODE(IMX415_2LANE_3840X2160_30FPS_10BIT_LINEAR,
		    297000000ULL, 14815, 1800, imx415_bayer_full,
		    imx415_mipi2lane_raw10_3840x2160_30fps_mclk_37m125),
	IMX415_MODE(IMX415_2LANE_1920X1080_30FPS_10BIT_LINEAR,
		    297000000ULL, 14815, 891, imx415_bayer_full,
		    imx415_mipi2lane_raw10_1920x1080_30fps_mclk_37m125),
	IMX415_MODE(IMX415_2LANE_1280X720_30FPS_10BIT_LINEAR,
		    297000000ULL, 14815, 891, imx415_bayer_full,
		    imx415_mipi2lane_raw10_1280x720_30fps_mclk_37m125),
	IMX415_MODE(IMX415_4LANE_3840X2160_30FPS_10BIT_LINEAR,
		    594000000ULL, 14815, 800, imx415_bayer_full,
		    imx415_mipi4lane_raw10_3840x2160_30fps_mclk_37m125),
	IMX415_HDR2(IMX415_2LANE_1920X1080_30FPS_12BIT_HDR2,
		    imx415_mipi2lane_raw12_1920x1080_30fps_hdr2_mclk_37m125),
};

static const u16 imx415_addrs[] = { 0x37, 0 };

static int imx415_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 raw = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, IMX415_REG_INCKSEL4, &raw);
	if (ret)
		return ret;
	if ((raw & 0xff) != IMX415_INCKSEL4_RESET)
		return -ENODEV;

	*id = IMX415_CHIP_ID;
	return 0;
}

static int imx415_write_table(struct k230_sensor *sensor,
			     const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int imx415_set_flip(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u8 orient = 0;
	int err = 0;

	if (hflip)
		orient |= 0x01;
	if (vflip)
		orient |= 0x02;
	cci_write(sensor->regmap, IMX415_REG_REVERSE, orient, &err);
	return err;
}

static int imx415_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	err = imx415_write_table(sensor, regs);
	if (err)
		return err;
	return imx415_set_flip(sensor, sensor->hflip, sensor->vflip);
}

static int imx415_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on) {
		cci_write(sensor->regmap, IMX415_REG_MODE,
			  IMX415_MODE_STREAMING, &err);
		if (err)
			return err;
		usleep_range(1000, 1100);
		cci_write(sensor->regmap, IMX415_REG_XMSTA,
			  IMX415_XMSTA_START, &err);
		return err;
	}
	cci_write(sensor->regmap, IMX415_REG_XMSTA, IMX415_XMSTA_STOP, &err);
	cci_write(sensor->regmap, IMX415_REG_MODE, IMX415_MODE_STANDBY, &err);
	return err;
}

static u32 imx415_even(u32 lines, u32 lo, u32 hi)
{
	lines = k230_clamp_u32(lines, lo, hi) & ~1u;
	if (lines < lo)
		lines = lo;
	return lines;
}

/* Long and short exposure and analogue gain are independent. RHS1 stays put. */
static int imx415_set_hdr_exposure(struct k230_sensor *sensor,
				   const struct k230_sensor_mode *mode,
				   const u32 *lines, u32 *applied)
{
	u32 lef, sef, shr0, shr1;
	int err;

	(void)mode;
	lef = imx415_even(lines[0], IMX415_HDR_LEF_MIN, IMX415_HDR_LEF_MAX);
	sef = lines[1] ? lines[1] : sensor->hdr_exp[1];
	sef = imx415_even(sef, IMX415_HDR_SEF_MIN, IMX415_HDR_SEF_MAX);
	shr0 = IMX415_HDR_FSC - lef;
	shr1 = IMX415_HDR_RHS1 - sef;
	applied[0] = lef;
	applied[1] = sef;
	applied[2] = 0;
	if (sensor->hdr_exp[0] == lef && sensor->hdr_exp[1] == sef)
		return 0;
	err = k230_ae_write24_le(sensor, 0x3050, shr0);
	if (!err)
		err = k230_ae_write24_le(sensor, 0x3054, shr1);
	if (!err)
		err = k230_ae_write24_le(sensor, 0x3060, IMX415_HDR_RHS1);
	if (err)
		return err;
	sensor->hdr_exp[0] = lef;
	sensor->hdr_exp[1] = sef;
	sensor->hdr_exp[2] = 0;
	sensor->exp_line = lef;
	return 0;
}

static int imx415_set_hdr_again(struct k230_sensor *sensor,
				const struct k230_sensor_mode *mode,
				const u32 *gain_x1000, u32 *applied)
{
	u32 g1 = gain_x1000[1] ? gain_x1000[1] : sensor->hdr_again[1];
	u32 c0, c1, a0, a1;
	int err = 0;

	(void)mode;
	if (!g1)
		g1 = gain_x1000[0];
	c0 = k230_sony_code(gain_x1000[0], 1000, 100000, 0x7ff);
	c1 = k230_sony_code(g1, 1000, 100000, 0x7ff);
	a0 = k230_sony_applied_of(c0);
	a1 = k230_sony_applied_of(c1);
	applied[0] = a0;
	applied[1] = a1;
	applied[2] = 0;
	if (sensor->hdr_again[0] == a0 && sensor->hdr_again[1] == a1)
		return 0;
	err = k230_ae_write(sensor, 0x3090, c0 & 0xff);
	if (!err)
		err = k230_ae_write(sensor, 0x3091, (c0 >> 8) & 0xff);
	if (!err)
		err = k230_ae_write(sensor, 0x3092, c1 & 0xff);
	if (!err)
		err = k230_ae_write(sensor, 0x3093, (c1 >> 8) & 0xff);
	if (err)
		return err;
	sensor->hdr_again[0] = a0;
	sensor->hdr_again[1] = a1;
	sensor->hdr_again[2] = 0;
	sensor->again_code = c0;
	return 0;
}

static int imx415_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_sony_exposure(sensor, 0x3050, lines, 3, applied);
}

static int imx415_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_sony_again(sensor, 0x3090, 2, gain_x1000, 1000, 100000,
			       0x7ff, applied);
}

static int imx415_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int imx415_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_sony_vts(sensor, 0x3024, vts, 0x3050, 3);
}

static const struct k230_sensor_ops imx415_ops = {
	.read_chip_id = imx415_read_chip_id,
	.set_mode = imx415_set_mode,
	.s_stream = imx415_s_stream,
	.set_exposure = imx415_set_exposure,
	.set_again = imx415_set_again,
	.set_dgain = imx415_set_dgain,
	.set_hdr_exposure = imx415_set_hdr_exposure,
	.set_hdr_again = imx415_set_hdr_again,
	.set_vts = imx415_set_vts,
	.group_hold = k230_sony_hold,
	.set_flip = imx415_set_flip,
};

const struct k230_sensor_desc imx415_desc = {
	.name = "imx415",
	.i2c_addrs = imx415_addrs,
	.chip_id = IMX415_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = imx415_modes,
	.num_modes = ARRAY_SIZE(imx415_modes),
	.power_on_delay_us = 2000,
	/* Same GBRG phase as imx415_bayer_full. Modes set .bayer explicitly. */
	.bayer = { K230_BAYER_GBRG, K230_BAYER_GBRG, K230_BAYER_GBRG, K230_BAYER_GBRG },
	.ops = &imx415_ops,
};
