// SPDX-License-Identifier: GPL-2.0
/*
 * IMX335 identity only. RTOS treats a successful read of 0x3912 as "present"
 * and does not require a particular value; some modules return 0x00.
 * The sel/div below are for a port that asks for the SoC clock. A module
 * with its own oscillator leaves needs_soc_mclk clear so the ID read still
 * succeeds while that clock stays gated. Linear modes follow the RTOS
 * CSI lists, including the 4-lane 2592x1944. 2DOL and 3DOL are the
 * CSI0 4-lane RAW10 tables. Register tables are generated into imx335_regs.c.
 */

#include <linux/module.h>
#include <linux/regmap.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"
#include "k230_sensor_uapi.h"

#define IMX335_REG_ID		CCI_REG8(0x3912)
#define IMX335_I2C_ADDR		0x1a
#define IMX335_MCLK_SEL		9
#define IMX335_MCLK_DIV		8
#define IMX335_LINK_FREQ	594000000ULL

#define IMX335_REG_MODE		CCI_REG8(0x3000)
#define IMX335_REG_HREVERSE	CCI_REG8(0x304e)
#define IMX335_REG_VREVERSE	CCI_REG8(0x304f)
#define IMX335_MODE_STANDBY	0x01
#define IMX335_MODE_STREAMING	0x00

extern const struct k230_reg imx335_mipi_2lane_raw12_1920x1080_30fps_mclk_24m_regs[];
extern const struct k230_reg imx335_mipi_2lane_raw12_2592x1944_30fps_mclk_24m_regs[];
extern const struct k230_reg imx335_mipi_2lane_raw12_1920x1080_30fps_mclk_74_25_regs[];
extern const struct k230_reg imx335_mipi_2lane_raw12_2592x1944_30fps_mclk_74_25_regs[];
extern const struct k230_reg imx335_mipi_4lane_raw12_2592x1944_30fps_mclk_24m_regs[];
extern const struct k230_reg imx335_mipi_4lane_raw12_2592x1944_30fps_mclk_74_25_regs[];

extern const struct k230_reg imx335_mipi_4lane_raw10_2592x1944_25fps_2dol_regs[];
extern const struct k230_reg imx335_mipi_4lane_raw10_2592x1944_7p5fps_3dol_regs[];

#define IMX335_DOL2_FSC		(3980u << 1)
#define IMX335_DOL2_RHS1	482u
#define IMX335_DOL3_FSC		(4500u << 2)
#define IMX335_DOL3_RHS1	986u
#define IMX335_DOL3_RHS2	2608u
/* chip_clk uses the 74.25 MHz table. An onboard crystal uses the 24 MHz table. */
#define IMX335_MODE(_type, _xtal, _chip) {			\
	K230_FIELDS(_type),					\
	.link_freq = IMX335_LINK_FREQ,				\
	.mclk = { .sel = IMX335_MCLK_SEL, .div = IMX335_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	/* Tables leave MDBIT at 10-bit. CSI must use RAW10. */	\
	.bit_width = 10,					\
	.phy_freq_mhz = 1200,					\
	.vts = 4500,						\
	.line_time_ns = 7407,					\
	.exp_min = 1,						\
	.exp_max_margin = 9,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 100000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 50000,				\
	.int_time_delay_frame = 1,				\
	.gain_delay_frame = 1,					\
	.regs = (_chip),					\
	.regs_xtal = (_xtal),					\
}

/* One table for both clocks: the RTOS CSI0 list does the same. */
#define IMX335_HDR(_type, _n, _stitch, _step, _line, _vts,		\
		   _lmin, _lmax, _smin, _smax, _vmin, _vmax, _svs, _regs) { \
	K230_FIELDS(_type),					\
	.link_freq = IMX335_LINK_FREQ,				\
	.mclk = { .sel = IMX335_MCLK_SEL, .div = IMX335_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 1200,					\
	.vts = (_vts),						\
	.line_time_ns = (_line),				\
	.exp_min = (_lmin),					\
	.exp_max_margin = 9,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 100000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 50000,				\
	.int_time_delay_frame = 1,				\
	.gain_delay_frame = 1,					\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
	.hdr_mode = K230_SENSOR_HDR_STITCH,			\
	.stitching_mode = (_stitch),				\
	.exp_num = (_n),					\
	.hdr_ratio_locked = 1,					\
	.exp_step = (_step),					\
	.exp_long_min = (_lmin),				\
	.exp_long_max = (_lmax),				\
	.exp_short_min = (_smin),				\
	.exp_short_max = (_smax),				\
	.exp_vs_min = (_vmin),					\
	.exp_vs_max = (_vmax),					\
	.hdr_ratio_ls_x1000 = 16000,				\
	.hdr_ratio_svs_x1000 = (_svs),				\
}

static const struct k230_sensor_mode imx335_modes[] = {
	IMX335_MODE(IMX335_2LANE_1920X1080_30FPS_12BIT_LINEAR,
		    imx335_mipi_2lane_raw12_1920x1080_30fps_mclk_24m_regs,
		    imx335_mipi_2lane_raw12_1920x1080_30fps_mclk_74_25_regs),
	IMX335_MODE(IMX335_2LANE_2592X1944_30FPS_12BIT_LINEAR,
		    imx335_mipi_2lane_raw12_2592x1944_30fps_mclk_24m_regs,
		    imx335_mipi_2lane_raw12_2592x1944_30fps_mclk_74_25_regs),
	IMX335_MODE(IMX335_4LANE_2592X1944_30FPS_12BIT_LINEAR,
		    imx335_mipi_4lane_raw12_2592x1944_30fps_mclk_24m_regs,
		    imx335_mipi_4lane_raw12_2592x1944_30fps_mclk_74_25_regs),
	IMX335_HDR(IMX335_4LANE_2592X1944_25FPS_10BIT_2DOL,
		   2, K230_SENSOR_STITCH_L_AND_S, 4, 5025, IMX335_DOL2_FSC,
		   64, 7460, 4, 464, 0, 0, 0,
		   imx335_mipi_4lane_raw10_2592x1944_25fps_2dol_regs),
	IMX335_HDR(IMX335_4LANE_2592X1944_7P5FPS_10BIT_3DOL,
		   3, K230_SENSOR_STITCH_3DOL, 6, 7407, IMX335_DOL3_FSC,
		   1536, 15360, 96, 960, 6, 60, 16000,
		   imx335_mipi_4lane_raw10_2592x1944_7p5fps_3dol_regs),
};

static const u16 imx335_addrs[] = { IMX335_I2C_ADDR, 0 };

static int imx335_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 raw = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, IMX335_REG_ID, &raw);
	if (ret)
		return ret;

	/*
	 * 0x3912 is not a stable ID byte on this module. Any ACK means the
	 * chip answered; the value itself is not reported.
	 */
	(void)raw;
	*id = 0x335;
	return 0;
}

static int imx335_write_table(struct k230_sensor *sensor,
			     const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

/* Registers the datasheet sets differently for inverted vertical readout. */
static const struct k230_reg imx335_vdir_normal[] = {
	{ 0x3081, 0x02 }, { 0x3083, 0x02 },
	{ 0x30b6, 0x00 }, { 0x30b7, 0x00 },
	{ 0x3116, 0x08 }, { 0x3117, 0x00 },
	{ 0, 0 },
};

static const struct k230_reg imx335_vdir_inverted[] = {
	{ 0x3081, 0xfe }, { 0x3083, 0xfe },
	{ 0x30b6, 0xfa }, { 0x30b7, 0x01 },
	{ 0x3116, 0x02 }, { 0x3117, 0x00 },
	{ 0, 0 },
};

/*
 * AREA3_ST_ADR_1 for inverted readout, keyed by the table's start and
 * width. Values were measured on the board so the flipped image covers
 * the same rows as the normal one; the datasheet value (start + width + 8)
 * moves the picture by 53 rows at 1080p and 65 rows at 2592x1944.
 */
static const struct {
	u16 start;
	u16 width;
	u16 start_inv;
} imx335_vwin[] = {
	{ 0x0260, 0x0890, 0x0a88 },	/* 1920x1080 crop */
	{ 0x00b0, 0x0f58, 0x0f88 },	/* 2592x1944 */
};

static void imx335_find_vwin(struct k230_sensor *sensor,
			     const struct k230_reg *regs)
{
	u16 start = 0, width = 0;
	unsigned int i;

	for (; regs->addr || regs->val; regs++) {
		switch (regs->addr) {
		case 0x3074: start = (start & 0xff00) | regs->val; break;
		case 0x3075: start = (start & 0x00ff) | (regs->val << 8); break;
		case 0x3076: width = (width & 0xff00) | regs->val; break;
		case 0x3077: width = (width & 0x00ff) | (regs->val << 8); break;
		}
	}
	sensor->vstart = start;
	sensor->vstart_inv = start + width + 8;
	for (i = 0; i < ARRAY_SIZE(imx335_vwin); i++) {
		if (imx335_vwin[i].start == start && imx335_vwin[i].width == width) {
			sensor->vstart_inv = imx335_vwin[i].start_inv;
			break;
		}
	}
}

static int imx335_write_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u8 rh = (sensor->mirror_base & ~0x01) | (hflip ? 0x01 : 0);
	u8 rv = (sensor->flip_base & ~0x01) | (vflip ? 0x01 : 0);
	u16 start = vflip ? sensor->vstart_inv : sensor->vstart;
	int err;

	/* VREVERSE, the window start and the drive registers must land in
	 * the same frame, otherwise one frame is read from the wrong rows.
	 */
	err = k230_sony_hold(sensor, true);
	if (err)
		return err;
	cci_write(sensor->regmap, IMX335_REG_HREVERSE, rh, &err);
	cci_write(sensor->regmap, IMX335_REG_VREVERSE, rv, &err);
	if (sensor->vstart) {
		cci_write(sensor->regmap, CCI_REG8(0x3074), start & 0xff, &err);
		cci_write(sensor->regmap, CCI_REG8(0x3075), start >> 8, &err);
	}
	if (!err)
		err = imx335_write_table(sensor, vflip ? imx335_vdir_inverted :
						 imx335_vdir_normal);
	k230_sony_hold(sensor, false);
	return err;
}

static int imx335_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	u8 base_h = 0, base_v = 0;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	err = imx335_write_table(sensor, regs);
	if (err)
		return err;
	imx335_find_vwin(sensor, regs);
	for (; regs->addr || regs->val; regs++) {
		if (regs->addr == 0x304e)
			base_h = regs->val;
		else if (regs->addr == 0x304f)
			base_v = regs->val;
	}
	sensor->mirror_base = base_h;
	sensor->flip_base = base_v;
	return imx335_write_orient(sensor, sensor->hflip, sensor->vflip);
}

static int imx335_set_flip(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	sensor->hflip = hflip;
	sensor->vflip = vflip;
	return imx335_write_orient(sensor, hflip, vflip);
}

static int imx335_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on) {
		cci_write(sensor->regmap, IMX335_REG_MODE,
			  IMX335_MODE_STREAMING, &err);
		return err;
	}
	err = imx335_write_orient(sensor, false, false);
	if (err)
		return err;
	cci_write(sensor->regmap, IMX335_REG_MODE, IMX335_MODE_STANDBY, &err);
	return err;
}

static int imx335_write16(struct k230_sensor *sensor, u16 addr, u32 val)
{
	int err = 0;

	cci_write(sensor->regmap, CCI_REG8(addr), val & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(addr + 1), (val >> 8) & 0xff, &err);
	return err;
}

/*
 * Ratio is locked. The long line count is aligned, then short and
 * very-short are long/16 and long/256. Analogue gain is written only
 * to the long registers; every lane reads that value back.
 */
static int imx335_set_hdr_exposure(struct k230_sensor *sensor,
				   const struct k230_sensor_mode *mode,
				   const u32 *lines, u32 *applied)
{
	u32 exp, exp_s, exp_vs = 0, shr0, shr1, shr2 = 0;
	int err = 0;

	if (!mode || mode->exp_num < 2)
		return -EINVAL;
	exp = k230_clamp_u32(lines[0], mode->exp_long_min, mode->exp_long_max);
	if (mode->exp_num == 2) {
		exp = ((exp + 2) >> 2) << 2;
		exp_s = DIV_ROUND_CLOSEST(exp, 64) << 2;
		exp_s = k230_clamp_u32(exp_s, mode->exp_short_min, mode->exp_short_max);
		shr0 = IMX335_DOL2_FSC - exp;
		shr1 = IMX335_DOL2_RHS1 - exp_s;
	} else {
		exp = DIV_ROUND_CLOSEST(exp, 6) * 6;
		exp_s = DIV_ROUND_CLOSEST(exp, 96) * 6;
		exp_s = k230_clamp_u32(exp_s, mode->exp_short_min, mode->exp_short_max);
		exp_vs = DIV_ROUND_CLOSEST(exp, 1536) * 6;
		exp_vs = k230_clamp_u32(exp_vs, mode->exp_vs_min, mode->exp_vs_max);
		shr0 = IMX335_DOL3_FSC - exp;
		shr1 = IMX335_DOL3_RHS1 - exp_s;
		shr2 = IMX335_DOL3_RHS2 - exp_vs;
	}
	applied[0] = exp;
	applied[1] = exp_s;
	applied[2] = exp_vs;
	if (sensor->hdr_exp[0] == exp && sensor->hdr_exp[1] == exp_s &&
	    sensor->hdr_exp[2] == exp_vs)
		return 0;
	err = imx335_write16(sensor, 0x3058, shr0);
	if (!err)
		err = imx335_write16(sensor, 0x305c, shr1);
	if (!err && mode->exp_num > 2)
		err = imx335_write16(sensor, 0x3060, shr2);
	if (err)
		return err;
	sensor->hdr_exp[0] = exp;
	sensor->hdr_exp[1] = exp_s;
	sensor->hdr_exp[2] = exp_vs;
	sensor->exp_line = exp;
	return 0;
}

static int imx335_set_hdr_again(struct k230_sensor *sensor,
				const struct k230_sensor_mode *mode,
				const u32 *gain_x1000, u32 *applied)
{
	u32 one = 0;
	int err;

	(void)mode;
	err = k230_sony_again(sensor, 0x30e8, 2, gain_x1000[0], 1000, 100000,
			      0x7ff, &one);
	if (err)
		return err;
	applied[0] = applied[1] = applied[2] = one;
	sensor->hdr_again[0] = one;
	sensor->hdr_again[1] = one;
	sensor->hdr_again[2] = one;
	return 0;
}

static int imx335_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_sony_exposure(sensor, 0x3058, lines, 2, applied);
}

static int imx335_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_sony_again(sensor, 0x30e8, 2, gain_x1000, 1000, 100000,
			       0x7ff, applied);
}

static int imx335_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int imx335_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_sony_vts(sensor, 0x3030, vts, 0x3058, 2);
}

static const struct k230_sensor_ops imx335_ops = {
	.read_chip_id = imx335_read_chip_id,
	.set_mode = imx335_set_mode,
	.s_stream = imx335_s_stream,
	.set_exposure = imx335_set_exposure,
	.set_again = imx335_set_again,
	.set_dgain = imx335_set_dgain,
	.set_hdr_exposure = imx335_set_hdr_exposure,
	.set_hdr_again = imx335_set_hdr_again,
	.set_vts = imx335_set_vts,
	.group_hold = k230_sony_hold,
	.set_flip = imx335_set_flip,
};

const struct k230_sensor_desc imx335_desc = {
	.name = "imx335",
	.i2c_addrs = imx335_addrs,
	.chip_id = 0x335,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = imx335_modes,
	.num_modes = ARRAY_SIZE(imx335_modes),
	.power_on_delay_us = 2000,
	.bayer = { K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB },
	.ops = &imx335_ops,
};

