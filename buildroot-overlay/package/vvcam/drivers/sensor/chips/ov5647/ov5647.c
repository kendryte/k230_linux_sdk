// SPDX-License-Identifier: GPL-2.0
/*
 * OV5647 identity. Address 0x36, ID 0x300a/0x300b = 0x5647.
 * MCLK is PLL0/4 divided by 16 (25 MHz). Userspace stores PHY bin 800M,
 * which is 800 Mbps, so the link frequency is 400 MHz.
 * Register tables are in ov5647_regs.c. libvvcam has one 25 MHz table
 * per resolution, so both clock pointers use it. 640x480 at 60 fps and
 * 2592x1944 at 10 fps share the tables of the 90 fps and 15 fps modes.
 */

#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define OV5647_CHIP_ID		0x5647
#define OV5647_REG_ID_H		CCI_REG8(0x300a)
#define OV5647_REG_ID_L		CCI_REG8(0x300b)
#define OV5647_REG_CTRL14	CCI_REG8(0x4814)
#define OV5647_REG_VFLIP	CCI_REG8(0x3820)
#define OV5647_REG_HMIRROR	CCI_REG8(0x3821)
#define OV5647_REG_STREAM	CCI_REG8(0x0100)
#define OV5647_REG_LANE		CCI_REG8(0x3018)
#define OV5647_FLIP_BIT		0x02
#define OV5647_MCLK_SEL		5
#define OV5647_MCLK_DIV		16
#define OV5647_LINK_FREQ	400000000ULL

extern const struct k230_reg ov5647_2592x1944_10bpp[];
extern const struct k230_reg ov5647_1920x1080_30fps[];
extern const struct k230_reg ov5647_1280x960_45fps[];
extern const struct k230_reg ov5647_1280x720_60fps[];
extern const struct k230_reg ov5647_640x480_10bpp[];

#define OV5647_MODE(_type, _vts, _line, _gain, _regs) {		\
	K230_FIELDS(_type),					\
	.link_freq = OV5647_LINK_FREQ,				\
	.mclk = { .sel = OV5647_MCLK_SEL, .div = OV5647_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 800,					\
	.vts = (_vts),						\
	.line_time_ns = (_line),				\
	.exp_min = 2,						\
	.exp_max_margin = 12,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = (_gain),				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = (_gain),				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
}

static const struct k230_sensor_mode ov5647_modes[] = {
	OV5647_MODE(OV5647_1920X1080_30FPS_10BIT_LINEAR, 1199, 27808, 8000,
		    ov5647_1920x1080_30fps),
    OV5647_MODE(OV5647_2592X1944_15FPS_10BIT_LINEAR, 2051, 32500, 8000,
		    ov5647_2592x1944_10bpp),
	OV5647_MODE(OV5647_1280X960_45FPS_10BIT_LINEAR, 1639, 20332, 16000,
		    ov5647_1280x960_45fps),
	OV5647_MODE(OV5647_1280X720_60FPS_10BIT_LINEAR, 1701, 19593, 24000,
		    ov5647_1280x720_60fps),
	OV5647_MODE(OV5647_640X480_90FPS_10BIT_LINEAR, 1721, 19373, 24000,
		    ov5647_640x480_10bpp),
	OV5647_MODE(OV5647_640X480_60FPS_10BIT_LINEAR, 1721, 19373, 24000,
		    ov5647_640x480_10bpp),
	/* libvvcam labels this 10 fps; its AE table is the 15 fps one. */
	OV5647_MODE(OV5647_2592X1944_10FPS_10BIT_LINEAR, 2051, 32500, 8000,
		    ov5647_2592x1944_10bpp),
};

static const u16 ov5647_addrs[] = { 0x36, 0 };

static int ov5647_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, OV5647_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, OV5647_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int ov5647_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++) {
		if (regs->addr == 0x3820)
			sensor->flip_base = regs->val;
		else if (regs->addr == 0x3821)
			sensor->mirror_base = regs->val;
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	}
	return err;
}

/* User flip is relative to the mirror bits already in the mode table. */
static int ov5647_apply_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u8 v = sensor->flip_base;
	u8 h = sensor->mirror_base;
	int err = 0;

	if (vflip)
		v ^= OV5647_FLIP_BIT;
	if (hflip)
		h ^= OV5647_FLIP_BIT;
	cci_write(sensor->regmap, OV5647_REG_VFLIP, v, &err);
	cci_write(sensor->regmap, OV5647_REG_HMIRROR, h, &err);
	return err;
}

static int ov5647_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	u64 ctrl14 = 0;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	err = k230_cci_read(sensor->regmap, OV5647_REG_CTRL14, &ctrl14);
	if (err)
		return err;
	cci_write(sensor->regmap, OV5647_REG_CTRL14, ctrl14 & ~(3 << 6), &err);
	if (err)
		return err;
	sensor->flip_base = 0;
	sensor->mirror_base = 0;
	err = ov5647_write_table(sensor, regs);
	if (err)
		return err;
	return ov5647_apply_orient(sensor, sensor->hflip, sensor->vflip);
}

static int ov5647_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on) {
		cci_write(sensor->regmap, OV5647_REG_STREAM, 0x01, &err);
		return err;
	}
	err = ov5647_apply_orient(sensor, false, false);
	if (err)
		return err;
	cci_write(sensor->regmap, OV5647_REG_LANE, 0xff, &err);
	cci_write(sensor->regmap, OV5647_REG_STREAM, 0x00, &err);
	return err;
}

static int ov5647_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_ov_exposure(sensor, 0x3501, 2, lines, 2, applied);
}

static int ov5647_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_ov_again(sensor, 0x350a, gain_x1000, 1000, 24000, 24 * 16,
			     applied);
}

static int ov5647_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int ov5647_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_ov_vts(sensor, vts);
}

static const struct k230_sensor_ops ov5647_ops = {
	.read_chip_id = ov5647_read_chip_id,
	.set_mode = ov5647_set_mode,
	.s_stream = ov5647_s_stream,
	.set_exposure = ov5647_set_exposure,
	.set_again = ov5647_set_again,
	.set_dgain = ov5647_set_dgain,
	.set_vts = ov5647_set_vts,
	.group_hold = k230_hold_noop,
	.set_flip = ov5647_apply_orient,
};

const struct k230_sensor_desc ov5647_desc = {
	.name = "ov5647",
	.i2c_addrs = ov5647_addrs,
	.chip_id = OV5647_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = ov5647_modes,
	.num_modes = ARRAY_SIZE(ov5647_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_GBRG, K230_BAYER_BGGR, K230_BAYER_RGGB, K230_BAYER_GRBG },
	.ops = &ov5647_ops,
};
